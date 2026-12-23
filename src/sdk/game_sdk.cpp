#include "sdk/game_sdk.h"

#include "core/hook_manager.h"
#include "core/logger.h"
#include "input/input_manager.h"
#include "sdk/memory.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

namespace horizon::sdk {

namespace {

struct Vec3 {
    float x, y, z;
};

struct MsvcStringView {
    const char* data;
    size_t size;
};

using GetPlayerPosFn = Vec3*(__fastcall*)(void* self, Vec3* outPos);
using UiSceneRenderFn = void(__fastcall*)(void* self, void* screenCtx, void* frameRenderObj);
using IntentSprintFn = void(__fastcall*)(
    void* a1, void* a2, void* a3, void* a4,
    void* a5, void* a6, void* a7, void* a8,
    void* a9, void* a10, void* a11, void* a12,
    void* a13, void* a14, void* a15, void* a16);
using ContainerModelGetFn = void*(__fastcall*)(void* self, void* outRet);
using GetLocalPlayerFn = void*(__fastcall*)(void* clientInstance);
using GetArmorContainerFn = void*(__fastcall*)(void* entityCtx);
using GetTimeOfDayFn = float(__fastcall*)(void* dim, int time, float a);
using RenderOutlineSelectionFn = void(__fastcall*)(
    void* self, void* baseActorRenderCtx, void* block, void* region, void* pos);
using RenderHitSelectFn = void(__fastcall*)(
    void* self, void* baseActorRenderCtx, void* region, void* pos, void* block);
using RenderMeshImmediatelyFn = void(__fastcall*)(
    void* screenCtx, void* tess, void* matPtr, void* a4, void* a5, void* a6);

GetPlayerPosFn g_origGetPlayerPos = nullptr;
UiSceneRenderFn g_origUiSceneRender = nullptr;
IntentSprintFn g_origIntentSprint = nullptr;
ContainerModelGetFn g_origInvModelGet = nullptr;
ContainerModelGetFn g_origArmorModelGet = nullptr;
GetArmorContainerFn g_getArmorContainerFn = nullptr;
GetTimeOfDayFn g_origGetTimeOfDay = nullptr;
RenderOutlineSelectionFn g_origRenderOutlineSelection = nullptr;
RenderHitSelectFn g_renderHitSelectFn = nullptr;
RenderMeshImmediatelyFn g_origRenderMeshImmediately = nullptr;

std::mutex g_stateMutex;
GameState g_state;
std::mutex g_invMutex;
InventorySnapshot g_invSnapshot;
std::string g_localPlayerName;
std::atomic<ULONGLONG> g_lastInvRefreshMs{0};

// Time Changer state (visual-only OverworldDimension::getTimeOfDay override)
std::atomic<bool> g_timeChangerEnabled{false};
std::atomic<float> g_timeChangerTicks{6000.0f};

// Block Outline state (LevelRendererPlayer::renderOutlineSelection + renderMeshImmediately + renderHitSelect)
std::atomic<bool> g_outlineEnabled{false};
std::atomic<bool> g_outlineFill{true};
std::atomic<bool> g_outlineRainbow{false};
std::mutex g_outlineColorMutex;
float g_outlineLineColor[4] = {0.22f, 0.74f, 0.97f, 0.95f};
float g_outlineFillColor[4] = {0.22f, 0.74f, 0.97f, 0.28f};
thread_local bool g_inOutlineSelection = false;
std::atomic<ULONGLONG> g_lastArmorRefreshMs{0};
std::atomic<uint32_t> g_invHookCalls{0};
std::atomic<uintptr_t> g_lastArmorModel{0};
std::atomic<uintptr_t> g_armorModelVt{0};
std::atomic<uintptr_t> g_livePlayerAddr{0};
std::atomic<bool> g_shuttingDown{false};
std::atomic<bool> g_scanRunning{false};
std::atomic<bool> g_scanCompleted{false};
std::atomic<bool> g_hooksInstalled{false};

std::atomic<uint32_t> g_getPosCalls{0};
std::atomic<uint32_t> g_hudCheckCalls{0};
std::atomic<uint32_t> g_sprintHookCalls{0};
std::atomic<ULONGLONG> g_lastPosTimeMs{0};
std::atomic<ULONGLONG> g_lastSprintTimeMs{0};
std::atomic<ULONGLONG> g_lastHudCheckTimeMs{0};
std::atomic<ULONGLONG> g_lastHudSceneTimeMs{0};
std::atomic<ULONGLONG> g_lastMenuSceneTimeMs{0};
std::atomic<bool> g_hasScreenInfo{false};
std::atomic<bool> g_isHudScreen{false};

// Fullbright (gfx_gamma), Zoom (gfx_field_of_view), GUI Scale (GuiData float scale) state
std::atomic<uintptr_t> g_floatOptionVtable{0};
std::atomic<uintptr_t> g_gammaOptionAddr{0};
std::atomic<uintptr_t> g_fovOptionAddr{0};
std::atomic<uintptr_t> g_guiDataAddr{0};
std::atomic<uintptr_t> g_guiDataVtable{0};
std::atomic<bool> g_guiDataScanRunning{false};
std::atomic<ULONGLONG> g_lastGuiDataScanMs{0};
bool g_fullbrightApplied = false;
float g_savedGamma = 0.5f;
float g_lastWrittenGamma = 0.0f;
bool g_zoomActive = false;
float g_savedFov = 70.0f;
float g_currentZoomFov = 70.0f;
bool g_guiScaleApplied = false;
float g_savedGuiScale = 2.0f;

// For speed calculation
Vec3 g_prevPos{};
ULONGLONG g_prevSpeedTimeMs = 0;
float g_smoothedSpeed = 0.0f;

// Read the exact UIControl root screen name from UIScene / screenCtx.
// Verified in live Minecraft Education 26.32 (getScreenName @ rva=0x7ABB1B0):
//   screenCtx + 0x40 -> VisualTree*
//   VisualTree + 0x48 -> shared_ptr holder
//   [VisualTree + 0x48] + 0x08 -> UIControl* rootCtrl
//   rootCtrl + 0x20 -> MSVC std::string mName (e.g. "hud_screen", "hud_crosshair_screen", "pause_screen")
bool ReadScreenNameFromCtx(void* screenCtx, std::string& outName) {
    uintptr_t ctx = reinterpret_cast<uintptr_t>(screenCtx);
    if (ctx < 0x10000) return false;
    uintptr_t visualTree = 0;
    if (!SafeReadVal(ctx + 0x40, visualTree) || visualTree < 0x10000) return false;
    uintptr_t rootHolder = 0;
    if (!SafeReadVal(visualTree + 0x48, rootHolder) || rootHolder < 0x10000) return false;
    uintptr_t rootCtrl = 0;
    if (!SafeReadVal(rootHolder + 0x08, rootCtrl) || rootCtrl < 0x10000) return false;
    return SafeReadMsvcString(rootCtrl + 0x20, outName) && !outName.empty();
}

bool IsHudSceneName(const std::string& name) {
    return name == "hud_screen" || name == "hud_crosshair_screen";
}

bool IsPassiveOverlayScreenName(const std::string& name) {
    return name == "toast_screen" || name == "debug_screen";
}

void RefreshInventoryFromPlayer(uintptr_t playerAddr);

uintptr_t CallGetLocalPlayerSafe(void* posObj) {
    if (!posObj || reinterpret_cast<uintptr_t>(posObj) < 0x10000) return 0;
    __try {
        uintptr_t ci = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(posObj) + 0x50);
        if (ci < 0x10000) return 0;
        uintptr_t vt = *reinterpret_cast<uintptr_t*>(ci);
        if (vt < 0x10000) return 0;
        auto fn = *reinterpret_cast<GetLocalPlayerFn*>(vt + 0xF8);
        if (!fn || reinterpret_cast<uintptr_t>(fn) < 0x10000) return 0;
        return reinterpret_cast<uintptr_t>(fn(reinterpret_cast<void*>(ci)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

uintptr_t CallGetArmorContainerSafe(uintptr_t playerAddr) {
    if (!g_getArmorContainerFn || playerAddr < 0x10000) return 0;
    __try {
        return reinterpret_cast<uintptr_t>(
            g_getArmorContainerFn(reinterpret_cast<void*>(playerAddr + 0x08)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

Vec3* __fastcall DetourGetPlayerPos(void* self, Vec3* outPos) {
    Vec3* ret = g_origGetPlayerPos(self, outPos);

    if (!g_shuttingDown.load() && outPos) {
        Vec3 p{};
        if (SafeReadVal(reinterpret_cast<uintptr_t>(outPos), p) &&
            std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
            uint32_t calls = ++g_getPosCalls;
            ULONGLONG now = GetTickCount64();
            g_lastPosTimeMs.store(now);

            // Live inventory + armor + arrows refresh directly from ClientInstance::getLocalPlayer()
            // without ever needing to open the inventory screen (matching Flarial/Latite/Horion)
            ULONGLONG prevRefresh = g_lastInvRefreshMs.load(std::memory_order_relaxed);
            if (now - prevRefresh >= 100) {
                uintptr_t lp = CallGetLocalPlayerSafe(self);
                if (lp > 0x10000) {
                    g_livePlayerAddr.store(lp, std::memory_order_relaxed);
                    RefreshInventoryFromPlayer(lp);
                }
            }

            std::lock_guard<std::mutex> lock(g_stateMutex);
            if (g_prevSpeedTimeMs != 0 && now > g_prevSpeedTimeMs) {
                float dt = static_cast<float>(now - g_prevSpeedTimeMs) / 1000.0f;
                if (dt >= 0.05f && dt < 2.0f) {
                    float dx = p.x - g_prevPos.x;
                    float dz = p.z - g_prevPos.z;
                    float inst = std::sqrt(dx * dx + dz * dz) / dt;
                    if (inst < 100.0f) {
                        g_smoothedSpeed = g_smoothedSpeed * 0.7f + inst * 0.3f;
                    }
                    g_prevPos = p;
                    g_prevSpeedTimeMs = now;
                }
            } else {
                g_prevPos = p;
                g_prevSpeedTimeMs = now;
            }

            g_state.inWorld = true;
            g_state.hasPosition = true;
            g_state.posX = p.x;
            g_state.posY = p.y;
            g_state.posZ = p.z;
            g_state.speedBps = g_smoothedSpeed;
            g_state.getPosCalls = calls;
            g_state.lastPosObj = reinterpret_cast<uintptr_t>(self);
        }
    }

    return ret;
}

void __fastcall DetourUiSceneRender(void* self, void* screenCtx, void* frameRenderObj) {
    g_origUiSceneRender(self, screenCtx, frameRenderObj);

    if (!g_shuttingDown.load() && self) {
        uint32_t calls = ++g_hudCheckCalls;
        ULONGLONG now = GetTickCount64();

        std::string sceneName;
        if (ReadScreenNameFromCtx(self, sceneName)) {
            g_hasScreenInfo.store(true, std::memory_order_relaxed);
            g_lastHudCheckTimeMs.store(now, std::memory_order_relaxed);

            if (IsHudSceneName(sceneName)) {
                g_lastHudSceneTimeMs.store(now, std::memory_order_relaxed);
            } else if (!IsPassiveOverlayScreenName(sceneName)) {
                g_lastMenuSceneTimeMs.store(now, std::memory_order_relaxed);
            }

            ULONGLONG lastHud = g_lastHudSceneTimeMs.load(std::memory_order_relaxed);
            ULONGLONG lastMenu = g_lastMenuSceneTimeMs.load(std::memory_order_relaxed);
            bool hudActive = (lastHud != 0) && (now - lastHud <= 250);
            bool menuActive = (lastMenu != 0) && (now - lastMenu <= 150);
            bool effectiveHud = hudActive && !menuActive;
            bool prevEffectiveHud = g_isHudScreen.exchange(effectiveHud, std::memory_order_relaxed);

            bool isMenuScene = !IsHudSceneName(sceneName) && !IsPassiveOverlayScreenName(sceneName);
            if ((prevEffectiveHud != effectiveHud) || (calls % 60) == 1 || (isMenuScene && (calls % 15) == 1)) {
                std::string displayName = effectiveHud ? std::string("hud_screen") : (isMenuScene ? sceneName : std::string());
                std::lock_guard<std::mutex> lock(g_stateMutex);
                g_state.hudCheckCalls = calls;
                g_state.lastScreenCtx = reinterpret_cast<uintptr_t>(self);
                if (!displayName.empty() && g_state.screenName != displayName) {
                    Logger::Info("UIScene::render screen: %s -> %s (effectiveHud=%d)",
                                 g_state.screenName.c_str(), displayName.c_str(), effectiveHud ? 1 : 0);
                    g_state.screenName = std::move(displayName);
                }
            }
        } else if ((calls % 60) == 1) {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_state.hudCheckCalls = calls;
            g_state.lastScreenCtx = reinterpret_cast<uintptr_t>(self);
        }
    }
}

bool WriteByteSafe(uintptr_t addr, uint8_t val) {
    if (addr < 0x10000) return false;
    __try {
        *reinterpret_cast<uint8_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteFloatSafe(uintptr_t addr, float val) {
    if (addr < 0x10000) return false;
    __try {
        *reinterpret_cast<float*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void ComputeRainbowRgb(float& r, float& g, float& b) {
    double t = static_cast<double>(GetTickCount64() % 4000ULL) / 4000.0;
    double h = t * 6.0;
    int i = static_cast<int>(h) % 6;
    float f = static_cast<float>(h - std::floor(h));
    float q = 1.0f - f;
    switch (i) {
        case 0: r = 1.0f; g = f;    b = 0.0f; break;
        case 1: r = q;    g = 1.0f; b = 0.0f; break;
        case 2: r = 0.0f; g = 1.0f; b = f;    break;
        case 3: r = 0.0f; g = q;    b = 1.0f; break;
        case 4: r = f;    g = 0.0f; b = 1.0f; break;
        default: r = 1.0f; g = 0.0f; b = q;   break;
    }
}

void WriteShaderColorSafe(void* screenCtx, float r, float g, float b, float a) {
    if (!screenCtx || reinterpret_cast<uintptr_t>(screenCtx) < 0x10000) return;
    __try {
        uintptr_t sc = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(screenCtx) + 0x30);
        if (sc < 0x10000) return;
        auto* col = reinterpret_cast<float*>(sc);
        col[0] = r;
        col[1] = g;
        col[2] = b;
        col[3] = a;
        *reinterpret_cast<uint8_t*>(sc + 0x10) = 1; // ShaderColor::dirty = true
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

float __fastcall DetourGetTimeOfDay(void* dim, int time, float a) {
    if (!g_shuttingDown.load() && g_timeChangerEnabled.load(std::memory_order_relaxed)) {
        float ticks = g_timeChangerTicks.load(std::memory_order_relaxed);
        float norm = std::fmod(ticks / 24000.0f - 0.25f, 1.0f);
        if (norm < 0.0f) norm += 1.0f;
        return norm;
    }
    return g_origGetTimeOfDay(dim, time, a);
}

void __fastcall DetourRenderMeshImmediately(
    void* screenCtx, void* tess, void* matPtr, void* a4, void* a5, void* a6) {
    if (!g_shuttingDown.load() && g_inOutlineSelection && g_outlineEnabled.load(std::memory_order_relaxed)) {
        float c[4]{};
        {
            std::lock_guard<std::mutex> lock(g_outlineColorMutex);
            std::memcpy(c, g_outlineLineColor, sizeof(c));
        }
        if (g_outlineRainbow.load(std::memory_order_relaxed)) {
            ComputeRainbowRgb(c[0], c[1], c[2]);
        }
        WriteShaderColorSafe(screenCtx, c[0], c[1], c[2], c[3]);
    }
    g_origRenderMeshImmediately(screenCtx, tess, matPtr, a4, a5, a6);
}

void CallRenderHitSelectSafe(void* self, void* baseActorRenderCtx, void* region, void* pos, void* block) {
    if (!g_renderHitSelectFn) return;
    __try {
        g_renderHitSelectFn(self, baseActorRenderCtx, region, pos, block);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall DetourRenderOutlineSelection(
    void* self, void* baseActorRenderCtx, void* block, void* region, void* pos) {
    bool active = !g_shuttingDown.load() && g_outlineEnabled.load(std::memory_order_relaxed);
    if (active) {
        g_inOutlineSelection = true;
    }
    g_origRenderOutlineSelection(self, baseActorRenderCtx, block, region, pos);
    if (active) {
        g_inOutlineSelection = false;

        if (g_outlineFill.load(std::memory_order_relaxed) && g_renderHitSelectFn && baseActorRenderCtx) {
            uintptr_t screenCtxAddr = 0;
            if (SafeReadVal(reinterpret_cast<uintptr_t>(baseActorRenderCtx) + 0x28, screenCtxAddr) &&
                screenCtxAddr > 0x10000) {
                float fc[4]{};
                {
                    std::lock_guard<std::mutex> lock(g_outlineColorMutex);
                    std::memcpy(fc, g_outlineFillColor, sizeof(fc));
                }
                if (g_outlineRainbow.load(std::memory_order_relaxed)) {
                    ComputeRainbowRgb(fc[0], fc[1], fc[2]);
                }
                void* screenCtx = reinterpret_cast<void*>(screenCtxAddr);
                WriteShaderColorSafe(screenCtx, fc[0], fc[1], fc[2], fc[3]);
                CallRenderHitSelectSafe(self, baseActorRenderCtx, region, pos, block);
                WriteShaderColorSafe(screenCtx, 1.0f, 1.0f, 1.0f, 1.0f);
            }
        }
    }
}

void __fastcall DetourIntentSprint(
    void* a1, void* a2, void* a3, void* a4,
    void* a5, void* a6, void* a7, void* a8,
    void* a9, void* a10, void* a11, void* a12,
    void* a13, void* a14, void* a15, void* a16) {
    g_origIntentSprint(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16);

    if (!g_shuttingDown.load() && a11 && a12 && a14) {
        uint32_t calls = ++g_sprintHookCalls;
        g_lastSprintTimeMs.store(GetTickCount64(), std::memory_order_relaxed);
        if (calls == 1 || (calls % 60) == 0) {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_state.sprintHookCalls = calls;
        }

        if (InputManager::IsSprintSignalWanted() && ((GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0)) {
            // Verified in IntentSprintTriggerSystem (RVA 0x4B96610):
            //   a11 (+0x00 bit 3 = 0x08): currently sprinting flag
            //   a12 (+0x04 float): forward movement input (> 0.0f when pressing W)
            //   a12 (+0x08 uint8): mSprinting output flag
            //   a12 (+0x0F == 1 && +0x10 == 0): sprint allowed (hunger > 6, etc.)
            //   a14 (+0x01 bit 1 = 0x02): StartSprinting action trigger bit
            uintptr_t stateAddr = reinterpret_cast<uintptr_t>(a12);
            uintptr_t flagsAddr = reinterpret_cast<uintptr_t>(a11);
            uintptr_t actionAddr = reinterpret_cast<uintptr_t>(a14);

            float moveY = 0.0f;
            uint8_t allowA = 0, allowB = 1;
            if (SafeReadVal(stateAddr + 0x04, moveY) &&
                SafeReadVal(stateAddr + 0x0F, allowA) &&
                SafeReadVal(stateAddr + 0x10, allowB) &&
                moveY > 0.5f && allowA == 1 && allowB == 0) {
                uint64_t moveFlags = 0;
                SafeReadVal(flagsAddr, moveFlags);
                if ((moveFlags & 0x08ULL) == 0) {
                    uint8_t actByte = 0;
                    if (SafeReadVal(actionAddr + 0x01, actByte)) {
                        WriteByteSafe(actionAddr + 0x01, static_cast<uint8_t>(actByte | 0x02));
                    }
                }
                WriteByteSafe(stateAddr + 0x08, 1);
            }
        }
    }
}

// Read "Damage" int32 from CompoundTag's MSVC std::map<std::string, CompoundTagVariant>
int32_t ReadCompoundTagDamage(uintptr_t compoundTag) {
    if (compoundTag < 0x10000) return 0;
    uintptr_t head = 0;
    uint64_t mapSize = 0;
    if (!SafeReadVal(compoundTag + 0x08, head) || head < 0x10000) return 0;
    if (!SafeReadVal(compoundTag + 0x10, mapSize) || mapSize == 0 || mapSize > 64) return 0;

    uintptr_t root = 0;
    if (!SafeReadVal(head + 0x08, root) || root < 0x10000 || root == head) return 0;

    // Iterative traversal (stack-based, bounded to 64 nodes)
    uintptr_t stack[64]{};
    int sp = 0;
    stack[sp++] = root;
    int visited = 0;
    while (sp > 0 && visited < 64) {
        uintptr_t node = stack[--sp];
        ++visited;
        uint8_t isNil = 1;
        if (!SafeReadVal(node + 0x19, isNil) || isNil != 0) continue;

        std::string key;
        if (SafeReadMsvcString(node + 0x20, key) && key == "Damage") {
            int32_t dmg = 0;
            if (SafeReadVal(node + 0x48, dmg) && dmg >= 0 && dmg < 100000) {
                return dmg;
            }
            return 0;
        }

        uintptr_t left = 0, right = 0;
        if (SafeReadVal(node + 0x00, left) && left > 0x10000 && left != head && sp < 63) {
            stack[sp++] = left;
        }
        if (SafeReadVal(node + 0x10, right) && right > 0x10000 && right != head && sp < 63) {
            stack[sp++] = right;
        }
    }
    return 0;
}

void ReadItemStackSlot(uintptr_t stackAddr, ItemSlotInfo& out) {
    out = ItemSlotInfo{};
    if (stackAddr < 0x10000) return;

    uint8_t count = 0;
    if (!SafeReadVal(stackAddr + 0x22, count) || count == 0) return;

    uintptr_t weakPtr = 0;
    if (!SafeReadVal(stackAddr + 0x08, weakPtr) || weakPtr < 0x10000) return;

    uintptr_t itemPtr = 0;
    if (!SafeReadVal(weakPtr, itemPtr) || itemPtr < 0x10000) return;

    std::string rawId;
    if (!SafeReadMsvcString(itemPtr + 0x0D8, rawId) || rawId.empty()) return;

    uint16_t maxDmg = 0;
    SafeReadVal(itemPtr + 0x150, maxDmg);

    int32_t dmg = 0;
    if (maxDmg > 0) {
        uintptr_t userData = 0;
        if (SafeReadVal(stackAddr + 0x10, userData) && userData > 0x10000) {
            dmg = ReadCompoundTagDamage(userData);
        }
    }

    out.empty = false;
    out.rawId = std::move(rawId);
    out.count = count;
    out.damage = dmg;
    out.maxDamage = static_cast<int32_t>(maxDmg);
}

void ReadArmorFromModel(uintptr_t armorModelAddr) {
    if (g_shuttingDown.load() || armorModelAddr < 0x10000) return;
    uintptr_t expectedVt = g_armorModelVt.load();
    uintptr_t curVt = 0;
    if (expectedVt && (!SafeReadVal(armorModelAddr, curVt) || curVt != expectedVt)) {
        g_lastArmorModel.store(0);
        return;
    }

    constexpr size_t kItemStackSize = 0x98;
    uintptr_t vecBegin = 0, vecEnd = 0;
    if (!SafeReadVal(armorModelAddr + 0x100, vecBegin) || !SafeReadVal(armorModelAddr + 0x108, vecEnd)) return;
    if (vecBegin < 0x10000 || vecEnd <= vecBegin) return;
    size_t count = (vecEnd - vecBegin) / kItemStackSize;
    if (count < 4 || count > 16) return;

    std::array<ItemSlotInfo, 4> armor{};
    for (size_t i = 0; i < 4; ++i) {
        ReadItemStackSlot(vecBegin + i * kItemStackSize, armor[i]);
    }

    std::lock_guard<std::mutex> lock(g_invMutex);
    g_invSnapshot.valid = true;
    g_invSnapshot.armor = std::move(armor);
}

void RefreshInventoryFromPlayer(uintptr_t playerAddr) {
    if (g_shuttingDown.load() || playerAddr < 0x10000) return;

    ULONGLONG now = GetTickCount64();
    ULONGLONG prev = g_lastInvRefreshMs.load();
    if (now - prev < 100) return;
    if (!g_lastInvRefreshMs.compare_exchange_strong(prev, now)) return;

    constexpr size_t kItemStackSize = 0x98;

    // 1. Live main inventory + hotbar + arrow count from Player::mSupplies->mInventory
    uintptr_t supplies = 0, inv = 0, vecBegin = 0, vecEnd = 0;
    bool gotInv = false;
    std::array<ItemSlotInfo, 36> items{};
    int32_t arrows = 0;
    if (SafeReadVal(playerAddr + 0x5B8, supplies) && supplies > 0x10000 &&
        SafeReadVal(supplies + 0xB8, inv) && inv > 0x10000 &&
        SafeReadVal(inv + 0x198, vecBegin) && SafeReadVal(inv + 0x1A0, vecEnd) &&
        vecBegin > 0x10000 && vecEnd > vecBegin) {
        size_t count = (vecEnd - vecBegin) / kItemStackSize;
        if (count >= 36 && count <= 64) {
            gotInv = true;
            for (size_t i = 0; i < 36; ++i) {
                ReadItemStackSlot(vecBegin + i * kItemStackSize, items[i]);
                if (!items[i].empty && items[i].rawId == "arrow") {
                    arrows += items[i].count;
                }
            }
        }
    }

    // 2. Live 4-slot armor directly from Player + 0x08 via getArmorContainer() -> SimpleContainer::mItems
    bool gotArmor = false;
    std::array<ItemSlotInfo, 4> armor{};
    uintptr_t armorCont = CallGetArmorContainerSafe(playerAddr);
    if (armorCont > 0x10000) {
        uintptr_t aBegin = 0, aEnd = 0;
        if (SafeReadVal(armorCont + 0x198, aBegin) && SafeReadVal(armorCont + 0x1A0, aEnd) &&
            aBegin > 0x10000 && aEnd > aBegin) {
            size_t aCount = (aEnd - aBegin) / kItemStackSize;
            if (aCount >= 4 && aCount <= 16) {
                gotArmor = true;
                for (size_t i = 0; i < 4; ++i) {
                    ReadItemStackSlot(aBegin + i * kItemStackSize, armor[i]);
                }
            }
        }
    }

    if (gotInv || gotArmor) {
        std::lock_guard<std::mutex> lock(g_invMutex);
        g_invSnapshot.valid = true;
        if (gotInv) {
            g_invSnapshot.items = std::move(items);
            g_invSnapshot.totalArrows = arrows;
        }
        if (gotArmor) {
            g_invSnapshot.armor = std::move(armor);
        }
    }

    if (!gotArmor) {
        uintptr_t armorModel = g_lastArmorModel.load();
        if (armorModel > 0x10000) {
            ReadArmorFromModel(armorModel);
        }
    }

    // Also read local player gamertag from Player + 0xBC0 for Tablist
    std::string localName;
    if (SafeReadMsvcString(playerAddr + 0xBC0, localName) && !localName.empty()) {
        std::lock_guard<std::mutex> lock(g_invMutex);
        g_localPlayerName = std::move(localName);
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_state.lastPlayerAddr = playerAddr;
    g_state.invHookCalls = g_invHookCalls.load();
}

void RefreshInventoryFromInvModel(uintptr_t invModelAddr) {
    if (g_shuttingDown.load() || invModelAddr < 0x10000) return;

    uintptr_t playerAddr = 0;
    if (SafeReadVal(invModelAddr + 0x118, playerAddr) && playerAddr > 0x10000) {
        g_livePlayerAddr.store(playerAddr, std::memory_order_relaxed);
        RefreshInventoryFromPlayer(playerAddr);
        return;
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG prev = g_lastInvRefreshMs.load();
    if (now - prev < 120) return;
    if (!g_lastInvRefreshMs.compare_exchange_strong(prev, now)) return;

    constexpr size_t kItemStackSize = 0x98;
    uintptr_t vecBegin = 0, vecEnd = 0;
    if (SafeReadVal(invModelAddr + 0x100, vecBegin) && SafeReadVal(invModelAddr + 0x108, vecEnd) &&
        vecBegin > 0x10000 && vecEnd > vecBegin) {
        size_t count = (vecEnd - vecBegin) / kItemStackSize;
        if (count >= 36 && count <= 64) {
            std::array<ItemSlotInfo, 36> items{};
            int32_t arrows = 0;
            for (size_t i = 0; i < 36; ++i) {
                ReadItemStackSlot(vecBegin + i * kItemStackSize, items[i]);
                if (!items[i].empty && items[i].rawId == "arrow") {
                    arrows += items[i].count;
                }
            }
            std::lock_guard<std::mutex> lock(g_invMutex);
            g_invSnapshot.valid = true;
            g_invSnapshot.items = std::move(items);
            g_invSnapshot.totalArrows = arrows;
        }
    }
}

void* __fastcall DetourInvModelGet(void* self, void* outRet) {
    void* ret = g_origInvModelGet(self, outRet);
    if (!g_shuttingDown.load() && self) {
        ++g_invHookCalls;
        RefreshInventoryFromInvModel(reinterpret_cast<uintptr_t>(self));
    }
    return ret;
}

void* __fastcall DetourArmorModelGet(void* self, void* outRet) {
    void* ret = g_origArmorModelGet(self, outRet);
    if (!g_shuttingDown.load() && self) {
        ++g_invHookCalls;
        uintptr_t addr = reinterpret_cast<uintptr_t>(self);
        uintptr_t vt = 0;
        if (SafeReadVal(addr, vt) && vt > 0x10000) {
            g_armorModelVt.store(vt);
            g_lastArmorModel.store(addr);
        }
        ULONGLONG now = GetTickCount64();
        ULONGLONG prev = g_lastArmorRefreshMs.load();
        if (now - prev >= 120 && g_lastArmorRefreshMs.compare_exchange_strong(prev, now)) {
            ReadArmorFromModel(addr);
        }
    }
    return ret;
}

// Given the LEA XREF to "SetRequestSprintTriggerSystem", find its vtable LEA,
// read vtable[5] (tick), and resolve the per-entity callback LEA (48 8D 05 ...) inside tick.
uintptr_t ResolveSprintTriggerCallback(const ModuleRange& range, uintptr_t regXref) {
    if (!regXref || regXref < 0x10000) return 0;
    uint8_t buf[256]{};
    if (!SafeRead(regXref, buf, sizeof(buf))) return 0;

    uintptr_t modEnd = range.base + range.size;
    for (size_t i = 7; i + 7 <= sizeof(buf); ++i) {
        if (buf[i] == 0x48 && buf[i + 1] == 0x8D && buf[i + 2] == 0x05) {
            int32_t disp = 0;
            std::memcpy(&disp, &buf[i + 3], sizeof(disp));
            uintptr_t candVt = regXref + i + 7 + static_cast<intptr_t>(disp);
            if (candVt < range.base || candVt + 64 > modEnd) continue;

            // Check if candVt looks like an ECS system vtable: slots 0..6 are code pointers in module
            uintptr_t slots[7]{};
            if (!SafeRead(candVt, slots, sizeof(slots))) continue;
            bool validVt = true;
            for (int s = 0; s < 7; ++s) {
                if (slots[s] < range.base + 0x1000 || slots[s] >= modEnd) {
                    validVt = false;
                    break;
                }
            }
            if (!validVt) continue;

            // Inspect vtable[5] (tick) for the per-entity callback LEA (48 8D 05 ...)
            uintptr_t tickFn = slots[5];
            uint8_t tickBuf[192]{};
            if (!SafeRead(tickFn, tickBuf, sizeof(tickBuf))) continue;
            for (size_t j = 0; j + 7 <= sizeof(tickBuf); ++j) {
                if (tickBuf[j] == 0x48 && tickBuf[j + 1] == 0x8D && tickBuf[j + 2] == 0x05) {
                    int32_t cdisp = 0;
                    std::memcpy(&cdisp, &tickBuf[j + 3], sizeof(cdisp));
                    uintptr_t cb = tickFn + j + 7 + static_cast<intptr_t>(cdisp);
                    if (cb >= range.base + 0x1000 && cb < modEnd) {
                        return cb;
                    }
                }
            }
        }
    }
    return 0;
}

// Given the LEA XREF to "map.position", scan backwards up to 512 bytes for:
//   48 8B 8B ?? ?? ?? ??   mov rcx, [rbx+disp]
//   48 8D 95 ?? ?? ?? ??   lea rdx, [rbp+disp]
//   E8 ?? ?? ?? ??         call getPlayerPosition
//   F3 0F 10               movss ...
uintptr_t ResolveGetPlayerPosFromMapPosXref(uintptr_t mapPosXref) {
    if (!mapPosXref || mapPosXref < 0x10000) return 0;
    uint8_t buf[768]{};
    uintptr_t start = mapPosXref - sizeof(buf);
    if (!SafeRead(start, buf, sizeof(buf))) return 0;

    for (size_t i = sizeof(buf) - 22; i > 0; --i) {
        if (buf[i] == 0x48 && buf[i + 1] == 0x8B && buf[i + 2] == 0x8B &&
            buf[i + 7] == 0x48 && buf[i + 8] == 0x8D && buf[i + 9] == 0x95 &&
            buf[i + 14] == 0xE8 &&
            buf[i + 19] == 0xF3 && buf[i + 20] == 0x0F && buf[i + 21] == 0x10) {
            int32_t rel = 0;
            std::memcpy(&rel, &buf[i + 15], sizeof(rel));
            uintptr_t callInstr = start + i + 14;
            uintptr_t target = callInstr + 5 + static_cast<intptr_t>(rel);
            return target;
        }
    }
    return 0;
}

// Resolve FloatOption::vftable from the inlined "gfx_gamma" option registration:
//   48 B8 67 66 78 5F 67 61 6D 6D   mov rax, "gfx_gamm"
// followed within ~0x140 bytes by:
//   48 8D 05 ?? ?? ?? ??            lea rax, [FloatOption::vftable]
uintptr_t ResolveFloatOptionVtable(const ModuleRange& range) {
    uintptr_t hit = FindPattern(range, "48 B8 67 66 78 5F 67 61 6D 6D");
    if (!hit) return 0;

    uint8_t buf[0x160]{};
    if (!SafeRead(hit, buf, sizeof(buf))) return 0;

    uintptr_t modEnd = range.base + range.size;
    for (size_t i = 10; i + 7 <= sizeof(buf); ++i) {
        if (buf[i] == 0x48 && buf[i + 1] == 0x8D && buf[i + 2] == 0x05) {
            int32_t disp = 0;
            std::memcpy(&disp, &buf[i + 3], sizeof(disp));
            uintptr_t candVt = hit + i + 7 + static_cast<intptr_t>(disp);
            if (candVt < range.base || candVt + 5 * sizeof(uintptr_t) > modEnd) continue;

            uintptr_t slots[5]{};
            if (!SafeRead(candVt, slots, sizeof(slots))) continue;
            bool valid = true;
            for (int s = 0; s < 5; ++s) {
                if (slots[s] < range.base + 0x1000 || slots[s] >= modEnd) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                return candVt;
            }
        }
    }
    return 0;
}

// Locate live FloatOption instances for "gfx_gamma" and "gfx_field_of_view" on the process heap.
void FindFloatOptions(uintptr_t floatOptionVtable, uintptr_t& outGammaOpt, uintptr_t& outFovOpt) {
    if (!floatOptionVtable) return;

    uintptr_t cur = 0x10000;
    constexpr uintptr_t kMaxUserAddr = 0x7FFFFFFFFFFFULL;

    while (cur < kMaxUserAddr && (!outGammaOpt || !outFovOpt)) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        uintptr_t regStart = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        uintptr_t regEnd = regStart + mbi.RegionSize;

        if (mbi.State == MEM_COMMIT &&
            (mbi.Protect & 0xFF) == PAGE_READWRITE &&
            !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
            mbi.RegionSize >= 0x28 &&
            mbi.RegionSize <= 64ULL * 1024 * 1024) {
            constexpr size_t kChunkBytes = 4096;
            uintptr_t chunkBuf[kChunkBytes / sizeof(uintptr_t)]{};
            for (uintptr_t page = regStart; page < regEnd && (!outGammaOpt || !outFovOpt); page += kChunkBytes) {
                size_t toRead = static_cast<size_t>(std::min<uintptr_t>(kChunkBytes, regEnd - page));
                if (toRead < sizeof(uintptr_t)) break;
                if (!SafeRead(page, chunkBuf, toRead)) continue;

                size_t qwords = toRead / sizeof(uintptr_t);
                for (size_t i = 0; i < qwords; ++i) {
                    if (chunkBuf[i] != floatOptionVtable) continue;

                    uintptr_t objAddr = page + i * sizeof(uintptr_t);
                    uintptr_t implPtr = 0;
                    if (!SafeReadVal(objAddr + 0x08, implPtr) || implPtr < 0x10000) continue;

                    std::string tag;
                    if (!SafeReadMsvcString(implPtr + 0x188, tag)) continue;

                    if (!outGammaOpt && tag == "gfx_gamma") {
                        outGammaOpt = objAddr;
                    } else if (!outFovOpt && tag == "gfx_field_of_view") {
                        outFovOpt = objAddr;
                    }
                    if (outGammaOpt && outFovOpt) return;
                }
            }
        }

        if (regEnd <= cur) break;
        cur = regEnd;
    }
}

// Locate the live GuiData instance on the process heap.
// Verified layout (Minecraft Education 26.32):
//   +0x00: GuiData::vftable (in main module)
//   +0x08: secondary vftable (vt1 > vt0 && vt1 - vt0 <= 0x100)
//   +0x40: Vec2 mTotalScreenSize (rawW, rawH)
//   +0x48: Vec2 mTotalScreenSizeRounded
//   +0x50: Vec2 mTotalScreenSizeScaled (rawW/scale, rawH/scale)
//   +0x5C: float mGuiScale
//   +0x60: float mInvGuiScale (1.0f / mGuiScale)
bool FindGuiData(const ModuleRange& range, float expectedW, float expectedH,
                 uintptr_t& outGuiData, uintptr_t& outVtable) {
    outGuiData = 0;
    outVtable = 0;
    if (!range.base || !range.size) return false;

    uintptr_t modLo = range.base;
    uintptr_t modHi = range.base + range.size;
    uintptr_t cur = 0x10000;
    constexpr uintptr_t kMaxUserAddr = 0x7FFFFFFFFFFFULL;

    while (cur < kMaxUserAddr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        uintptr_t regStart = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        uintptr_t regEnd = regStart + mbi.RegionSize;

        if (mbi.State == MEM_COMMIT &&
            (mbi.Protect & 0xFF) == PAGE_READWRITE &&
            !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
            mbi.RegionSize >= 0x80 &&
            mbi.RegionSize <= 64ULL * 1024 * 1024) {
            constexpr size_t kChunkBytes = 4096;
            uintptr_t chunkBuf[kChunkBytes / sizeof(uintptr_t)]{};
            for (uintptr_t page = regStart; page < regEnd; page += kChunkBytes) {
                size_t toRead = static_cast<size_t>(std::min<uintptr_t>(kChunkBytes, regEnd - page));
                if (toRead < 2 * sizeof(uintptr_t)) break;
                if (!SafeRead(page, chunkBuf, toRead)) continue;

                size_t qwords = toRead / sizeof(uintptr_t);
                for (size_t i = 0; i + 1 < qwords; ++i) {
                    uintptr_t vt0 = chunkBuf[i];
                    if (vt0 < modLo || vt0 >= modHi) continue;
                    uintptr_t vt1 = chunkBuf[i + 1];
                    if (vt1 <= vt0 || vt1 >= modHi || (vt1 - vt0) > 0x100) continue;

                    uintptr_t cand = page + i * sizeof(uintptr_t);
                    float f[9]{};
                    if (!SafeRead(cand + 0x40, f, sizeof(f))) continue;

                    float rawW = f[0];
                    float rawH = f[1];
                    float scaledW = f[4];
                    float scaledH = f[5];
                    float scale = f[7];
                    float invScale = f[8];

                    if (!std::isfinite(rawW) || !std::isfinite(rawH) ||
                        !std::isfinite(scaledW) || !std::isfinite(scaledH) ||
                        !std::isfinite(scale) || !std::isfinite(invScale)) {
                        continue;
                    }
                    if (rawW < 300.0f || rawW > 16384.0f || rawH < 200.0f || rawH > 16384.0f) continue;
                    if (std::fabs(rawW - std::round(rawW)) > 0.05f ||
                        std::fabs(rawH - std::round(rawH)) > 0.05f) continue;
                    if (expectedW > 100.0f && expectedH > 100.0f) {
                        if (std::fabs(rawW - expectedW) > 4.0f || std::fabs(rawH - expectedH) > 4.0f) continue;
                    }
                    if (scale < 0.4f || scale > 12.0f) continue;
                    if (std::fabs(invScale - (1.0f / scale)) > 0.005f) continue;
                    if (std::fabs(scaledW - (rawW / scale)) > 4.0f ||
                        std::fabs(scaledH - (rawH / scale)) > 4.0f) continue;

                    outGuiData = cand;
                    outVtable = vt0;
                    return true;
                }
            }
        }

        if (regEnd <= cur) break;
        cur = regEnd;
    }
    return false;
}

bool ApplyGuiDataScaleSafe(uintptr_t guiDataAddr, uintptr_t expectedVt, float scale) {
    if (guiDataAddr < 0x10000 || !expectedVt) return false;
    if (!std::isfinite(scale) || scale < 0.4f || scale > 8.0f) return false;

    uintptr_t curVt = 0;
    if (!SafeReadVal(guiDataAddr, curVt) || curVt != expectedVt) return false;

    float rawSize[2]{};
    if (!SafeRead(guiDataAddr + 0x40, rawSize, sizeof(rawSize))) return false;
    float rawW = rawSize[0];
    float rawH = rawSize[1];
    if (!std::isfinite(rawW) || !std::isfinite(rawH) || rawW < 200.0f || rawH < 200.0f) return false;

    float scaledW = rawW / scale;
    float scaledH = rawH / scale;
    float invScale = 1.0f / scale;

    bool ok = true;
    ok &= WriteFloatSafe(guiDataAddr + 0x48, rawW);
    ok &= WriteFloatSafe(guiDataAddr + 0x4C, rawH);
    ok &= WriteFloatSafe(guiDataAddr + 0x50, scaledW);
    ok &= WriteFloatSafe(guiDataAddr + 0x54, scaledH);
    ok &= WriteFloatSafe(guiDataAddr + 0x5C, scale);
    ok &= WriteFloatSafe(guiDataAddr + 0x60, invScale);
    return ok;
}

struct GuiDataScanParams {
    float w;
    float h;
};

DWORD WINAPI GuiDataRescanThread(LPVOID param) {
    auto* p = reinterpret_cast<GuiDataScanParams*>(param);
    float w = p ? p->w : 0.0f;
    float h = p ? p->h : 0.0f;
    delete p;

    if (!g_shuttingDown.load() && g_guiDataAddr.load() == 0) {
        ModuleRange range = GetMainModuleRange();
        uintptr_t gd = 0, vt = 0;
        if (FindGuiData(range, w, h, gd, vt)) {
            g_guiDataVtable.store(vt);
            g_guiDataAddr.store(gd);
            float curScale = 0.0f;
            SafeReadVal(gd + 0x5C, curScale);
            Logger::Info("Resolved GuiData @ %p (vt rva=0x%llX, scale=%.2f)",
                         reinterpret_cast<void*>(gd),
                         static_cast<unsigned long long>(vt - range.base), curScale);
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_state.guiDataAddr = gd;
            g_state.currentGuiScale = curScale;
        }
    }
    g_guiDataScanRunning.store(false);
    return 0;
}

DWORD WINAPI SdkScanThread(LPVOID) {
    if (g_scanRunning.exchange(true)) {
        return 0;
    }

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_state.scanning = true;
        g_state.statusMessage = "Scanning Minecraft Education 26.32...";
    }

    Sleep(200);

    ModuleRange range = GetMainModuleRange();
    Logger::Info("SDK 26.32 scan started: base=%p size=0x%zX",
                 reinterpret_cast<void*>(range.base), range.size);

    uintptr_t fnGetPlayerPos = 0;
    uintptr_t fnHudScreenCheck = 0;
    uintptr_t fnSprintTrigger = 0;

    // 1. Resolve & hook UIScene::render FIRST via "UIScene - render" string XREF
    //    (only called for actively rendered UIScenes each frame, matching Horion/Latite/Flarial)
    auto uiRenderStrs = FindAsciiStrings(range, "UIScene - render");
    Logger::Info("String 'UIScene - render' matches: %zu", uiRenderStrs.size());
    for (uintptr_t sAddr : uiRenderStrs) {
        auto xrefs = FindRipLeaXrefs(range, sAddr);
        Logger::Info("  UIScene - render @ %p -> %zu xrefs", reinterpret_cast<void*>(sAddr), xrefs.size());
        for (uintptr_t xref : xrefs) {
            uintptr_t fnStart = FindFunctionStart(xref);
            if (fnStart) {
                fnHudScreenCheck = fnStart;
                Logger::Info("Resolved UIScene::render @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(fnStart),
                             static_cast<unsigned long long>(fnStart - range.base));
                break;
            }
        }
        if (fnHudScreenCheck) break;
    }
    if (fnHudScreenCheck && !g_origUiSceneRender) {
        HookManager::CreateAndEnable(
            reinterpret_cast<void*>(fnHudScreenCheck),
            reinterpret_cast<void*>(&DetourUiSceneRender),
            reinterpret_cast<void**>(&g_origUiSceneRender),
            "Game::UIScene::render");
    }

    // 2. Resolve & hook getPlayerPosition via "map.position" string XREF
    auto mapPosStrs = FindAsciiStrings(range, "map.position");
    Logger::Info("String 'map.position' matches: %zu", mapPosStrs.size());
    for (uintptr_t sAddr : mapPosStrs) {
        auto xrefs = FindRipLeaXrefs(range, sAddr);
        Logger::Info("  map.position @ %p -> %zu xrefs", reinterpret_cast<void*>(sAddr), xrefs.size());
        for (uintptr_t xref : xrefs) {
            uintptr_t cand = ResolveGetPlayerPosFromMapPosXref(xref);
            if (cand) {
                fnGetPlayerPos = cand;
                Logger::Info("Resolved getPlayerPosition @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(cand),
                             static_cast<unsigned long long>(cand - range.base));
                break;
            }
        }
        if (fnGetPlayerPos) break;
    }
    if (fnGetPlayerPos && !g_origGetPlayerPos) {
        HookManager::CreateAndEnable(
            reinterpret_cast<void*>(fnGetPlayerPos),
            reinterpret_cast<void*>(&DetourGetPlayerPos),
            reinterpret_cast<void**>(&g_origGetPlayerPos),
            "Game::getPlayerPosition");
    }

    // 3. Resolve IntentSprintTriggerSystem per-entity callback for native Toggle/Auto Sprint
    auto sprintStrs = FindAsciiStrings(range, "IntentSprintTriggerSystem");
    Logger::Info("String 'IntentSprintTriggerSystem' matches: %zu", sprintStrs.size());
    for (uintptr_t sAddr : sprintStrs) {
        auto xrefs = FindRipLeaXrefs(range, sAddr);
        Logger::Info("  IntentSprintTriggerSystem @ %p -> %zu xrefs", reinterpret_cast<void*>(sAddr), xrefs.size());
        for (uintptr_t xref : xrefs) {
            uintptr_t cand = ResolveSprintTriggerCallback(range, xref);
            if (cand) {
                fnSprintTrigger = cand;
                Logger::Info("Resolved IntentSprintTriggerSystem cb @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(cand),
                             static_cast<unsigned long long>(cand - range.base));
                break;
            }
        }
        if (fnSprintTrigger) break;
    }

    // 4. Resolve gfx_gamma & gfx_field_of_view FloatOptions (Fullbright & Zoom)
    uintptr_t floatOptVt = ResolveFloatOptionVtable(range);
    uintptr_t gammaOptAddr = 0;
    uintptr_t fovOptAddr = 0;
    if (floatOptVt) {
        g_floatOptionVtable.store(floatOptVt);
        Logger::Info("Resolved FloatOption::vftable @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(floatOptVt),
                     static_cast<unsigned long long>(floatOptVt - range.base));
        for (int attempt = 0; attempt < 5 && (!gammaOptAddr || !fovOptAddr); ++attempt) {
            FindFloatOptions(floatOptVt, gammaOptAddr, fovOptAddr);
            if (!gammaOptAddr || !fovOptAddr) Sleep(400);
        }
        if (gammaOptAddr) {
            g_gammaOptionAddr.store(gammaOptAddr);
            float curGamma = 0.0f;
            SafeReadVal(gammaOptAddr + 0x18, curGamma);
            Logger::Info("Resolved gfx_gamma FloatOption @ %p (current=%.3f)",
                         reinterpret_cast<void*>(gammaOptAddr), curGamma);
        } else {
            Logger::Error("gfx_gamma FloatOption instance not found on heap");
        }
        if (fovOptAddr) {
            g_fovOptionAddr.store(fovOptAddr);
            float curFov = 0.0f;
            SafeReadVal(fovOptAddr + 0x18, curFov);
            Logger::Info("Resolved gfx_field_of_view FloatOption @ %p (current=%.1f)",
                         reinterpret_cast<void*>(fovOptAddr), curFov);
        } else {
            Logger::Error("gfx_field_of_view FloatOption instance not found on heap");
        }
    } else {
        Logger::Error("FloatOption::vftable not found via gfx_gamma pattern");
    }

    // 4b. Resolve live GuiData for float GUI Scale Changer
    uintptr_t guiDataAddr = 0;
    uintptr_t guiDataVt = 0;
    if (FindGuiData(range, 0.0f, 0.0f, guiDataAddr, guiDataVt)) {
        g_guiDataVtable.store(guiDataVt);
        g_guiDataAddr.store(guiDataAddr);
        float curScale = 0.0f;
        SafeReadVal(guiDataAddr + 0x5C, curScale);
        Logger::Info("Resolved GuiData @ %p (vt rva=0x%llX, scale=%.2f)",
                     reinterpret_cast<void*>(guiDataAddr),
                     static_cast<unsigned long long>(guiDataVt - range.base), curScale);
    } else {
        Logger::Info("GuiData not yet found on initial scan (will resolve using viewport size)");
    }

    // 5. Resolve PlayerInventoryContainerModel & ArmorContainerModel _getContainer for Inventory/Armor HUD
    uintptr_t fnInvModelGet = FindPattern(
        range,
        "56 57 48 83 EC 28 48 89 D6 48 8B 89 18 01 00 00 48 8B 81 B8 05 00 00 48 8B B8 B8 00 00 00");
    if (fnInvModelGet) {
        Logger::Info("Resolved InvModel::_getContainer @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(fnInvModelGet),
                     static_cast<unsigned long long>(fnInvModelGet - range.base));
    } else {
        Logger::Error("InvModel::_getContainer pattern not found");
    }

    uintptr_t fnArmorModelGet = FindPattern(
        range,
        "56 57 53 48 83 EC 20 48 89 D6 48 89 CF 48 8B 89 18 01 00 00 48 83 C1 08 E8");
    if (fnArmorModelGet) {
        Logger::Info("Resolved ArmorModel::_getContainer @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(fnArmorModelGet),
                     static_cast<unsigned long long>(fnArmorModelGet - range.base));
        // Resolve the direct getArmorContainer(Player + 0x08) call target at +0x18 (E8 rel32)
        int32_t rel = 0;
        if (SafeReadVal(fnArmorModelGet + 0x19, rel)) {
            uintptr_t getArmorFn = fnArmorModelGet + 0x1D + static_cast<intptr_t>(rel);
            if (getArmorFn >= range.base + 0x1000 && getArmorFn < range.base + range.size) {
                g_getArmorContainerFn = reinterpret_cast<GetArmorContainerFn>(getArmorFn);
                Logger::Info("Resolved getArmorContainer @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(getArmorFn),
                             static_cast<unsigned long long>(getArmorFn - range.base));
            }
        }
    } else {
        Logger::Error("ArmorModel::_getContainer pattern not found");
    }

    // 6. Resolve OverworldDimension::getTimeOfDay for visual-only Time Changer
    uintptr_t fnGetTimeOfDay = FindPattern(
        range,
        "48 63 C2 48 69 C8 F1 19 76 05 48 89 CA 48 C1 EA 3F 48 C1 F9 29 01 D1 69 C9 C0 5D 00 00 29 C8");
    if (fnGetTimeOfDay) {
        Logger::Info("Resolved OverworldDimension::getTimeOfDay @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(fnGetTimeOfDay),
                     static_cast<unsigned long long>(fnGetTimeOfDay - range.base));
    } else {
        Logger::Error("OverworldDimension::getTimeOfDay pattern not found");
    }

    // 7. Resolve LevelRendererPlayer::renderOutlineSelection + renderMeshImmediately + renderHitSelect for Block Outline
    uintptr_t fnOutlineSel = FindPattern(
        range,
        "55 41 57 41 56 41 54 56 57 53 48 81 EC 10 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 95 80 01 00 00");
    uintptr_t fnRenderMeshImm = 0;
    if (fnOutlineSel) {
        Logger::Info("Resolved LevelRendererPlayer::renderOutlineSelection @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(fnOutlineSel),
                     static_cast<unsigned long long>(fnOutlineSel - range.base));
        // Verified at +0xE60: E8 rel32 -> renderMeshImmediately
        uint8_t op = 0;
        int32_t rel = 0;
        if (SafeReadVal(fnOutlineSel + 0xE60, op) && op == 0xE8 && SafeReadVal(fnOutlineSel + 0xE61, rel)) {
            uintptr_t cand = fnOutlineSel + 0xE65 + static_cast<intptr_t>(rel);
            if (cand >= range.base + 0x1000 && cand < range.base + range.size) {
                fnRenderMeshImm = cand;
                Logger::Info("Resolved renderMeshImmediately @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(fnRenderMeshImm),
                             static_cast<unsigned long long>(fnRenderMeshImm - range.base));
            }
        }
    } else {
        Logger::Error("LevelRendererPlayer::renderOutlineSelection pattern not found");
    }

    // Resolve LevelRendererPlayer::renderHitSelect directly adjacent to renderOutlineSelection (+0xF50)
    // to guarantee zero false matches elsewhere in the binary
    uintptr_t fnHitSelect = 0;
    if (fnOutlineSel) {
        static constexpr uint8_t kHitSelectSig[16] = {
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
            0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x98
        };
        uint8_t probe[16]{};
        uintptr_t cand = fnOutlineSel + 0xF50;
        if (SafeRead(cand, probe, sizeof(probe)) && std::memcmp(probe, kHitSelectSig, sizeof(kHitSelectSig)) == 0) {
            fnHitSelect = cand;
        }
    }
    if (fnHitSelect) {
        g_renderHitSelectFn = reinterpret_cast<RenderHitSelectFn>(fnHitSelect);
        Logger::Info("Resolved LevelRendererPlayer::renderHitSelect @ %p (rva=0x%llX)",
                     reinterpret_cast<void*>(fnHitSelect),
                     static_cast<unsigned long long>(fnHitSelect - range.base));
    } else {
        Logger::Error("LevelRendererPlayer::renderHitSelect not found at renderOutlineSelection+0xF50");
    }

    bool anyHook = (g_origGetPlayerPos != nullptr) || (g_origUiSceneRender != nullptr);
    if (!g_hooksInstalled.load()) {
        if (fnSprintTrigger && !g_origIntentSprint) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnSprintTrigger),
                reinterpret_cast<void*>(&DetourIntentSprint),
                reinterpret_cast<void**>(&g_origIntentSprint),
                "Game::IntentSprintTriggerSystem");
        }
        if (fnInvModelGet && !g_origInvModelGet) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnInvModelGet),
                reinterpret_cast<void*>(&DetourInvModelGet),
                reinterpret_cast<void**>(&g_origInvModelGet),
                "Game::InvModelGetContainer");
        }
        if (fnArmorModelGet && !g_origArmorModelGet) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnArmorModelGet),
                reinterpret_cast<void*>(&DetourArmorModelGet),
                reinterpret_cast<void**>(&g_origArmorModelGet),
                "Game::ArmorModelGetContainer");
        }
        if (fnGetTimeOfDay && !g_origGetTimeOfDay) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnGetTimeOfDay),
                reinterpret_cast<void*>(&DetourGetTimeOfDay),
                reinterpret_cast<void**>(&g_origGetTimeOfDay),
                "Game::OverworldDimension::getTimeOfDay");
        }
        if (fnOutlineSel && fnRenderMeshImm && !g_origRenderOutlineSelection) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnOutlineSel),
                reinterpret_cast<void*>(&DetourRenderOutlineSelection),
                reinterpret_cast<void**>(&g_origRenderOutlineSelection),
                "Game::LevelRendererPlayer::renderOutlineSelection");
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnRenderMeshImm),
                reinterpret_cast<void*>(&DetourRenderMeshImmediately),
                reinterpret_cast<void**>(&g_origRenderMeshImmediately),
                "Game::renderMeshImmediately");
        }
        g_hooksInstalled.store(anyHook);
    }

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_state.initialized = true;
        g_state.scanning = false;
        g_state.moduleBase = range.base;
        g_state.moduleSize = range.size;
        g_state.getPosHookAddr = fnGetPlayerPos;
        g_state.hudCheckHookAddr = fnHudScreenCheck;
        g_state.sprintHookAddr = fnSprintTrigger;
        g_state.gammaOptionAddr = gammaOptAddr;
        if (gammaOptAddr) {
            SafeReadVal(gammaOptAddr + 0x18, g_state.currentGamma);
        }
        g_state.fovOptionAddr = fovOptAddr;
        if (fovOptAddr) {
            SafeReadVal(fovOptAddr + 0x18, g_state.currentFov);
        }
        g_state.guiDataAddr = guiDataAddr;
        if (guiDataAddr) {
            SafeReadVal(guiDataAddr + 0x5C, g_state.currentGuiScale);
        }
        g_state.invHookAddr = fnInvModelGet;
        g_state.armorHookAddr = fnArmorModelGet;
        g_state.timeHookAddr = fnGetTimeOfDay;
        g_state.outlineHookAddr = fnOutlineSel;

        int hookedCount = (fnGetPlayerPos ? 1 : 0) + (fnHudScreenCheck ? 1 : 0) +
                          (fnSprintTrigger ? 1 : 0) + (gammaOptAddr ? 1 : 0) +
                          (fovOptAddr ? 1 : 0) + (guiDataAddr ? 1 : 0) +
                          ((fnInvModelGet || fnArmorModelGet) ? 1 : 0) +
                          (fnGetTimeOfDay ? 1 : 0) + (fnOutlineSel ? 1 : 0);
        if (hookedCount == 9) {
            g_state.statusMessage = "Active (All 9 SDK targets hooked)";
        } else if (hookedCount > 0) {
            g_state.statusMessage = "Partial (" + std::to_string(hookedCount) + "/9 targets active)";
        } else {
            g_state.statusMessage = "Hooks not found (check horizon.log)";
        }
    }

    g_scanCompleted.store(true, std::memory_order_relaxed);
    g_scanRunning.store(false);
    return 0;
}

} // namespace

void GameSdk::StartAsyncInit() {
    HANDLE h = CreateThread(nullptr, 0, SdkScanThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
}

void GameSdk::RescanAsync() {
    if (g_scanRunning.load()) return;
    StartAsyncInit();
}

void GameSdk::Shutdown() {
    g_shuttingDown.store(true);
    uintptr_t expectedVt = g_floatOptionVtable.load();
    // Restore original gamma if Fullbright was active
    uintptr_t optAddr = g_gammaOptionAddr.load();
    if (g_fullbrightApplied && optAddr && expectedVt) {
        uintptr_t curVt = 0;
        if (SafeReadVal(optAddr, curVt) && curVt == expectedVt) {
            WriteFloatSafe(optAddr + 0x18, g_savedGamma);
        }
        g_fullbrightApplied = false;
    }
    // Restore original FOV if Zoom was active
    uintptr_t fovAddr = g_fovOptionAddr.load();
    if (g_zoomActive && fovAddr && expectedVt) {
        uintptr_t curVt = 0;
        if (SafeReadVal(fovAddr, curVt) && curVt == expectedVt) {
            WriteFloatSafe(fovAddr + 0x18, g_savedFov);
        }
        g_zoomActive = false;
    }
    // Restore original GUI scale if GUI Scale Changer was active
    uintptr_t gdAddr = g_guiDataAddr.load();
    uintptr_t gdVt = g_guiDataVtable.load();
    if (g_guiScaleApplied && gdAddr && gdVt) {
        ApplyGuiDataScaleSafe(gdAddr, gdVt, g_savedGuiScale);
        g_guiScaleApplied = false;
    }
}

void GameSdk::UpdateFullbright(bool enabled, float targetGamma) {
    if (g_shuttingDown.load()) return;

    uintptr_t optAddr = g_gammaOptionAddr.load();
    uintptr_t expectedVt = g_floatOptionVtable.load();
    if (!optAddr || !expectedVt) return;

    // Validate object is still a live FloatOption
    uintptr_t curVt = 0;
    if (!SafeReadVal(optAddr, curVt) || curVt != expectedVt) {
        g_gammaOptionAddr.store(0);
        g_fullbrightApplied = false;
        return;
    }

    float curVal = 0.0f;
    if (!SafeReadVal(optAddr + 0x18, curVal)) return;

    if (enabled) {
        if (!g_fullbrightApplied) {
            // Remember user's normal gamma (clamp to sane range in case it was already boosted)
            g_savedGamma = (curVal >= 0.0f && curVal <= 2.0f) ? curVal : 0.5f;
            g_fullbrightApplied = true;
            g_lastWrittenGamma = -1.0f;
        }
        if (std::fabs(curVal - targetGamma) > 0.01f) {
            if (WriteFloatSafe(optAddr + 0x18, targetGamma)) {
                g_lastWrittenGamma = targetGamma;
                curVal = targetGamma;
            }
        }
    } else if (g_fullbrightApplied) {
        WriteFloatSafe(optAddr + 0x18, g_savedGamma);
        g_fullbrightApplied = false;
        curVal = g_savedGamma;
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_state.currentGamma = curVal;
}

void GameSdk::UpdateZoom(bool enabled, bool zoomHeld, float targetFov, bool smooth, float dt) {
    if (g_shuttingDown.load()) return;

    uintptr_t fovAddr = g_fovOptionAddr.load();
    uintptr_t expectedVt = g_floatOptionVtable.load();
    if (!fovAddr || !expectedVt) return;

    uintptr_t curVt = 0;
    if (!SafeReadVal(fovAddr, curVt) || curVt != expectedVt) {
        g_fovOptionAddr.store(0);
        g_zoomActive = false;
        return;
    }

    float curVal = 0.0f;
    if (!SafeReadVal(fovAddr + 0x18, curVal)) return;

    bool wantZoom = enabled && zoomHeld;
    float clampedTarget = std::clamp(targetFov, 10.0f, 65.0f);

    if (wantZoom) {
        if (!g_zoomActive) {
            g_savedFov = (curVal >= 30.0f && curVal <= 120.0f) ? curVal : 70.0f;
            g_currentZoomFov = curVal;
            g_zoomActive = true;
        }
        if (smooth) {
            float k = 1.0f - std::exp(-16.0f * std::clamp(dt, 0.0001f, 0.1f));
            g_currentZoomFov += (clampedTarget - g_currentZoomFov) * k;
        } else {
            g_currentZoomFov = clampedTarget;
        }
        if (WriteFloatSafe(fovAddr + 0x18, g_currentZoomFov)) {
            curVal = g_currentZoomFov;
        }
    } else if (g_zoomActive) {
        if (smooth && enabled) {
            float k = 1.0f - std::exp(-16.0f * std::clamp(dt, 0.0001f, 0.1f));
            g_currentZoomFov += (g_savedFov - g_currentZoomFov) * k;
            if (std::fabs(g_currentZoomFov - g_savedFov) < 0.15f) {
                g_currentZoomFov = g_savedFov;
                g_zoomActive = false;
            }
        } else {
            g_currentZoomFov = g_savedFov;
            g_zoomActive = false;
        }
        if (WriteFloatSafe(fovAddr + 0x18, g_currentZoomFov)) {
            curVal = g_currentZoomFov;
        }
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_state.currentFov = curVal;
}

void GameSdk::UpdateGuiScale(bool enabled, float targetScale, uint32_t viewportW, uint32_t viewportH) {
    if (g_shuttingDown.load()) return;

    uintptr_t gdAddr = g_guiDataAddr.load();
    uintptr_t gdVt = g_guiDataVtable.load();
    if (!gdAddr || !gdVt) {
        if (viewportW > 100 && viewportH > 100 && !g_guiDataScanRunning.load()) {
            ULONGLONG now = GetTickCount64();
            ULONGLONG prev = g_lastGuiDataScanMs.load();
            if (prev == 0 || (now - prev) > 3000) {
                if (g_lastGuiDataScanMs.compare_exchange_strong(prev, now) &&
                    !g_guiDataScanRunning.exchange(true)) {
                    auto* params = new GuiDataScanParams{
                        static_cast<float>(viewportW),
                        static_cast<float>(viewportH)
                    };
                    HANDLE h = CreateThread(nullptr, 0, GuiDataRescanThread, params, 0, nullptr);
                    if (h) {
                        CloseHandle(h);
                    } else {
                        delete params;
                        g_guiDataScanRunning.store(false);
                    }
                }
            }
        }
        return;
    }

    uintptr_t curVt = 0;
    if (!SafeReadVal(gdAddr, curVt) || curVt != gdVt) {
        g_guiDataAddr.store(0);
        g_guiScaleApplied = false;
        return;
    }

    float curScale = 0.0f;
    if (!SafeReadVal(gdAddr + 0x5C, curScale) || !std::isfinite(curScale)) return;

    float clampedTarget = std::clamp(targetScale, 0.50f, 4.00f);

    if (enabled) {
        if (!g_guiScaleApplied) {
            g_savedGuiScale = (curScale >= 0.5f && curScale <= 8.0f) ? curScale : 2.0f;
            g_guiScaleApplied = true;
        }
        float rawW = 0.0f, scaledW = 0.0f;
        SafeReadVal(gdAddr + 0x40, rawW);
        SafeReadVal(gdAddr + 0x50, scaledW);
        bool needsApply = (std::fabs(curScale - clampedTarget) > 0.002f) ||
                          (rawW > 200.0f && std::fabs(scaledW - (rawW / clampedTarget)) > 1.5f);
        if (needsApply) {
            if (ApplyGuiDataScaleSafe(gdAddr, gdVt, clampedTarget)) {
                curScale = clampedTarget;
            }
        }
    } else if (g_guiScaleApplied) {
        ApplyGuiDataScaleSafe(gdAddr, gdVt, g_savedGuiScale);
        g_guiScaleApplied = false;
        curScale = g_savedGuiScale;
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_state.guiDataAddr = gdAddr;
    g_state.currentGuiScale = curScale;
}

InventorySnapshot GameSdk::GetInventory() {
    std::lock_guard<std::mutex> lock(g_invMutex);
    return g_invSnapshot;
}

void GameSdk::UpdateTimeChanger(bool enabled, float timeTicks) {
    g_timeChangerEnabled.store(enabled, std::memory_order_relaxed);
    g_timeChangerTicks.store(std::clamp(timeTicks, 0.0f, 24000.0f), std::memory_order_relaxed);
}

void GameSdk::UpdateBlockOutline(bool enabled, const float lineColor[4],
                                 bool fillEnabled, const float fillColor[4],
                                 bool rainbow) {
    g_outlineEnabled.store(enabled, std::memory_order_relaxed);
    g_outlineFill.store(fillEnabled, std::memory_order_relaxed);
    g_outlineRainbow.store(rainbow, std::memory_order_relaxed);
    if (lineColor && fillColor) {
        std::lock_guard<std::mutex> lock(g_outlineColorMutex);
        std::memcpy(g_outlineLineColor, lineColor, sizeof(g_outlineLineColor));
        std::memcpy(g_outlineFillColor, fillColor, sizeof(g_outlineFillColor));
    }
}

std::vector<PlayerListEntryInfo> GameSdk::GetPlayerList() {
    std::vector<PlayerListEntryInfo> out;
    std::string localName;
    {
        std::lock_guard<std::mutex> lock(g_invMutex);
        localName = g_localPlayerName;
    }
    if (!localName.empty()) {
        out.push_back({localName, true});
    }
    return out;
}

GameState GameSdk::GetState() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    ULONGLONG now = GetTickCount64();
    ULONGLONG lastPos = g_lastPosTimeMs.load(std::memory_order_relaxed);
    ULONGLONG lastSprint = g_lastSprintTimeMs.load(std::memory_order_relaxed);
    bool posRecent = (lastPos != 0) && (now - lastPos <= 3000);
    bool sprintRecent = (lastSprint != 0) && (now - lastSprint <= 3000);

    if (!posRecent) {
        g_state.hasPosition = false;
        g_state.speedBps = 0.0f;
    }
    g_state.inWorld = posRecent || sprintRecent;
    return g_state;
}

bool GameSdk::HasScreenInfo() {
    if (!g_hasScreenInfo.load(std::memory_order_relaxed)) return false;
    ULONGLONG last = g_lastHudCheckTimeMs.load(std::memory_order_relaxed);
    if (last == 0) return false;
    return (GetTickCount64() - last) <= 2500;
}

bool GameSdk::IsHudScreen() {
    ULONGLONG now = GetTickCount64();
    ULONGLONG lastHud = g_lastHudSceneTimeMs.load(std::memory_order_relaxed);
    ULONGLONG lastMenu = g_lastMenuSceneTimeMs.load(std::memory_order_relaxed);
    bool hudActive = (lastHud != 0) && (now - lastHud <= 250);
    bool menuActive = (lastMenu != 0) && (now - lastMenu <= 150);
    return hudActive && !menuActive;
}

bool GameSdk::ShouldShowHud() {
    // 1. Authoritative, fresh screen-hook info (tracks full UI scene stack accurately)
    if (HasScreenInfo()) {
        return IsHudScreen();
    }

    // 2. Fallback: if world-activity hooks have fired in this session, use live in-world status
    ULONGLONG now = GetTickCount64();
    ULONGLONG lastPos = g_lastPosTimeMs.load(std::memory_order_relaxed);
    ULONGLONG lastSprint = g_lastSprintTimeMs.load(std::memory_order_relaxed);
    if (lastPos != 0 || lastSprint != 0) {
        return (lastPos != 0 && now - lastPos <= 3000) ||
               (lastSprint != 0 && now - lastSprint <= 3000);
    }

    // 3. During initial startup scan (~1-2s), avoid flashing on the launch splash screen
    if (!g_scanCompleted.load(std::memory_order_relaxed)) {
        return false;
    }

    // 4. Fail-open: if SDK screen/world hooks could not attach in this environment,
    //    still show the HUD rather than hiding it permanently.
    return true;
}

} // namespace horizon::sdk
