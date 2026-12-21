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
using HudScreenCheckFn = void(__fastcall*)(void* self, void* screenCtx);
using IsScreenFn = bool(__fastcall*)(void* screenCtx, const MsvcStringView* name);
using IntentSprintFn = void(__fastcall*)(
    void* a1, void* a2, void* a3, void* a4,
    void* a5, void* a6, void* a7, void* a8,
    void* a9, void* a10, void* a11, void* a12,
    void* a13, void* a14, void* a15, void* a16);
using ContainerModelGetFn = void*(__fastcall*)(void* self, void* outRet);

GetPlayerPosFn g_origGetPlayerPos = nullptr;
HudScreenCheckFn g_origHudScreenCheck = nullptr;
IntentSprintFn g_origIntentSprint = nullptr;
ContainerModelGetFn g_origInvModelGet = nullptr;
ContainerModelGetFn g_origArmorModelGet = nullptr;

std::mutex g_stateMutex;
GameState g_state;
std::mutex g_invMutex;
InventorySnapshot g_invSnapshot;
std::atomic<ULONGLONG> g_lastInvRefreshMs{0};
std::atomic<ULONGLONG> g_lastArmorRefreshMs{0};
std::atomic<uint32_t> g_invHookCalls{0};
std::atomic<uintptr_t> g_lastArmorModel{0};
std::atomic<uintptr_t> g_armorModelVt{0};
std::atomic<bool> g_shuttingDown{false};
std::atomic<bool> g_scanRunning{false};
std::atomic<bool> g_hooksInstalled{false};

std::atomic<uint32_t> g_getPosCalls{0};
std::atomic<uint32_t> g_hudCheckCalls{0};
std::atomic<uint32_t> g_sprintHookCalls{0};
std::atomic<ULONGLONG> g_lastPosTimeMs{0};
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

// Known Minecraft Education screen names to probe via vtable+0x1C0 isScreen()
constexpr const char* kKnownScreens[] = {
    "hud_screen",
    "pause_screen",
    "start_screen",
    "play_screen",
    "inventory_screen",
    "creative_inventory_screen",
    "chat_screen",
    "settings_screen",
    "death_screen",
    "progress_screen",
    "code_builder_screen",
};

bool CallIsScreenSafe(void* screenCtx, const char* name, bool& outResult) {
    __try {
        uintptr_t vtable = *reinterpret_cast<uintptr_t*>(screenCtx);
        if (vtable < 0x10000) return false;
        auto fn = *reinterpret_cast<IsScreenFn*>(vtable + 0x1C0);
        if (!fn) return false;
        MsvcStringView sv{name, std::strlen(name)};
        outResult = fn(screenCtx, &sv);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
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

void __fastcall DetourHudScreenCheck(void* self, void* screenCtx) {
    g_origHudScreenCheck(self, screenCtx);

    if (!g_shuttingDown.load() && screenCtx) {
        uint32_t calls = ++g_hudCheckCalls;

        // Probe active screen name every 10 calls to keep overhead negligible
        std::string detected;
        if ((calls % 10) == 1) {
            for (const char* name : kKnownScreens) {
                bool match = false;
                if (CallIsScreenSafe(screenCtx, name, match) && match) {
                    detected = name;
                    break;
                }
            }
        }

        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_state.hudCheckCalls = calls;
        g_state.lastScreenCtx = reinterpret_cast<uintptr_t>(screenCtx);
        if (!detected.empty()) {
            g_hasScreenInfo.store(true);
            g_isHudScreen.store(detected == "hud_screen");
            g_state.screenName = detected;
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

void __fastcall DetourIntentSprint(
    void* a1, void* a2, void* a3, void* a4,
    void* a5, void* a6, void* a7, void* a8,
    void* a9, void* a10, void* a11, void* a12,
    void* a13, void* a14, void* a15, void* a16) {
    g_origIntentSprint(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16);

    if (!g_shuttingDown.load() && a11 && a12 && a14) {
        uint32_t calls = ++g_sprintHookCalls;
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

void RefreshInventoryFromInvModel(uintptr_t invModelAddr) {
    if (g_shuttingDown.load() || invModelAddr < 0x10000) return;

    ULONGLONG now = GetTickCount64();
    ULONGLONG prev = g_lastInvRefreshMs.load();
    if (now - prev < 120) return;
    if (!g_lastInvRefreshMs.compare_exchange_strong(prev, now)) return;

    constexpr size_t kItemStackSize = 0x98;
    uintptr_t playerAddr = 0;
    SafeReadVal(invModelAddr + 0x118, playerAddr);

    // Pure read-only inventory snapshot (prefer live Player::mSupplies->mInventory, fallback to invModel+0x100)
    uintptr_t vecBegin = 0, vecEnd = 0;
    bool gotVec = false;
    if (playerAddr > 0x10000) {
        uintptr_t supplies = 0, inv = 0;
        if (SafeReadVal(playerAddr + 0x5B8, supplies) && supplies > 0x10000 &&
            SafeReadVal(supplies + 0xB8, inv) && inv > 0x10000 &&
            SafeReadVal(inv + 0x198, vecBegin) && SafeReadVal(inv + 0x1A0, vecEnd) &&
            vecBegin > 0x10000 && vecEnd > vecBegin) {
            size_t count = (vecEnd - vecBegin) / kItemStackSize;
            if (count >= 36 && count <= 64) gotVec = true;
        }
    }
    if (!gotVec) {
        if (SafeReadVal(invModelAddr + 0x100, vecBegin) && SafeReadVal(invModelAddr + 0x108, vecEnd) &&
            vecBegin > 0x10000 && vecEnd > vecBegin) {
            size_t count = (vecEnd - vecBegin) / kItemStackSize;
            if (count >= 36 && count <= 64) gotVec = true;
        }
    }

    if (gotVec) {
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

    // Also refresh armor from the last captured ArmorContainerModel (pure read-only, zero game calls)
    uintptr_t armorModel = g_lastArmorModel.load();
    if (armorModel > 0x10000) {
        ReadArmorFromModel(armorModel);
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    if (playerAddr > 0x10000) g_state.lastPlayerAddr = playerAddr;
    g_state.invHookCalls = g_invHookCalls.load();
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

    Sleep(1000);

    ModuleRange range = GetMainModuleRange();
    Logger::Info("SDK 26.32 scan started: base=%p size=0x%zX",
                 reinterpret_cast<void*>(range.base), range.size);

    uintptr_t fnGetPlayerPos = 0;
    uintptr_t fnHudScreenCheck = 0;
    uintptr_t fnSprintTrigger = 0;

    // 1. Resolve getPlayerPosition via "map.position" string XREF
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

    // 2. Resolve hud_screen checker via "hud_screen" string XREF
    auto hudStrs = FindAsciiStrings(range, "hud_screen");
    Logger::Info("String 'hud_screen' matches: %zu", hudStrs.size());
    for (uintptr_t sAddr : hudStrs) {
        auto xrefs = FindRipLeaXrefs(range, sAddr);
        Logger::Info("  hud_screen @ %p -> %zu xrefs", reinterpret_cast<void*>(sAddr), xrefs.size());
        for (uintptr_t xref : xrefs) {
            uintptr_t fnStart = FindFunctionStart(xref);
            if (fnStart) {
                fnHudScreenCheck = fnStart;
                Logger::Info("Resolved hud_screen check fn @ %p (rva=0x%llX)",
                             reinterpret_cast<void*>(fnStart),
                             static_cast<unsigned long long>(fnStart - range.base));
                break;
            }
        }
        if (fnHudScreenCheck) break;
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
    } else {
        Logger::Error("ArmorModel::_getContainer pattern not found");
    }

    bool anyHook = false;
    if (!g_hooksInstalled.load()) {
        if (fnGetPlayerPos) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnGetPlayerPos),
                reinterpret_cast<void*>(&DetourGetPlayerPos),
                reinterpret_cast<void**>(&g_origGetPlayerPos),
                "Game::getPlayerPosition");
        }
        if (fnHudScreenCheck) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnHudScreenCheck),
                reinterpret_cast<void*>(&DetourHudScreenCheck),
                reinterpret_cast<void**>(&g_origHudScreenCheck),
                "Game::hudScreenCheck");
        }
        if (fnSprintTrigger) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnSprintTrigger),
                reinterpret_cast<void*>(&DetourIntentSprint),
                reinterpret_cast<void**>(&g_origIntentSprint),
                "Game::IntentSprintTriggerSystem");
        }
        if (fnInvModelGet) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnInvModelGet),
                reinterpret_cast<void*>(&DetourInvModelGet),
                reinterpret_cast<void**>(&g_origInvModelGet),
                "Game::InvModelGetContainer");
        }
        if (fnArmorModelGet) {
            anyHook |= HookManager::CreateAndEnable(
                reinterpret_cast<void*>(fnArmorModelGet),
                reinterpret_cast<void*>(&DetourArmorModelGet),
                reinterpret_cast<void**>(&g_origArmorModelGet),
                "Game::ArmorModelGetContainer");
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

        int hookedCount = (fnGetPlayerPos ? 1 : 0) + (fnHudScreenCheck ? 1 : 0) +
                          (fnSprintTrigger ? 1 : 0) + (gammaOptAddr ? 1 : 0) +
                          (fovOptAddr ? 1 : 0) + (guiDataAddr ? 1 : 0) +
                          ((fnInvModelGet || fnArmorModelGet) ? 1 : 0);
        if (hookedCount == 7) {
            g_state.statusMessage = "Active (All 7 SDK targets hooked)";
        } else if (hookedCount > 0) {
            g_state.statusMessage = "Partial (" + std::to_string(hookedCount) + "/7 targets active)";
        } else {
            g_state.statusMessage = "Hooks not found (check horizon.log)";
        }
    }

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

GameState GameSdk::GetState() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    // Mark out-of-world if getPlayerPosition hasn't fired for 3 seconds
    ULONGLONG lastPos = g_lastPosTimeMs.load();
    if (lastPos == 0 || (GetTickCount64() - lastPos > 3000)) {
        g_state.inWorld = false;
        g_state.hasPosition = false;
        g_state.speedBps = 0.0f;
    }
    return g_state;
}

bool GameSdk::HasScreenInfo() {
    return g_hasScreenInfo.load();
}

bool GameSdk::IsHudScreen() {
    return g_isHudScreen.load();
}

} // namespace horizon::sdk
