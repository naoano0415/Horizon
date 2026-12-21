#include "input/input_manager.h"

#include "core/logger.h"
#include "modules/module_manager.h"
#include "sdk/game_sdk.h"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <atomic>
#include <deque>
#include <mutex>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace horizon {

namespace {

std::atomic<bool> g_menuOpen{false};
std::atomic<bool> g_hudEditMode{false};
HWND g_coreHwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
bool g_win32ImguiInit = false;

std::mutex g_cpsMutex;
std::deque<ULONGLONG> g_leftClicks;
std::deque<ULONGLONG> g_rightClicks;
ULONGLONG g_lastRawLeftTime = 0;
ULONGLONG g_lastRawRightTime = 0;
ULONGLONG g_lastBlockedLeftTime = 0;
ULONGLONG g_lastBlockedRightTime = 0;

bool g_prevRShift = false;
bool g_prevInsert = false;
bool g_prevEscape = false;
bool g_prevLmb = false;
bool g_prevRmb = false;
bool g_prevSprintToggleKey = false;
std::atomic<bool> g_sprintToggled{false};
std::atomic<ULONGLONG> g_lastMenuToggleMs{0};

bool TryAcceptClick(bool isLeft) {
    ULONGLONG now = GetTickCount64();
    auto& q = isLeft ? g_leftClicks : g_rightClicks;

    HudModule* lim = ModuleManager::FindByKey("cps_limiter");
    bool limitActive = lim && lim->enabled && !g_menuOpen.load() && !g_hudEditMode.load();
    if (limitActive && lim->cpsLimitOnlyInGame && sdk::GameSdk::HasScreenInfo() && !sdk::GameSdk::IsHudScreen()) {
        limitActive = false;
    }
    if (limitActive) {
        if (isLeft && !lim->limitLeftCps) limitActive = false;
        if (!isLeft && !lim->limitRightCps) limitActive = false;
    }

    std::lock_guard<std::mutex> lock(g_cpsMutex);
    while (!q.empty() && now - q.front() > 1000) {
        q.pop_front();
    }

    if (limitActive) {
        int cap = isLeft ? lim->maxLeftCps : lim->maxRightCps;
        if (cap < 1) cap = 1;
        if (static_cast<int>(q.size()) >= cap) {
            if (isLeft) g_lastBlockedLeftTime = now;
            else g_lastBlockedRightTime = now;
            return false;
        }
    }

    q.push_back(now);
    return true;
}

void RecordClick(std::deque<ULONGLONG>& q) {
    ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_cpsMutex);
    q.push_back(now);
    while (!q.empty() && now - q.front() > 1000) {
        q.pop_front();
    }
}

int CountRecentClicks(std::deque<ULONGLONG>& q) {
    ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_cpsMutex);
    while (!q.empty() && now - q.front() > 1000) {
        q.pop_front();
    }
    return static_cast<int>(q.size());
}

bool IsInteractiveOverlay() {
    return g_menuOpen.load() || g_hudEditMode.load();
}

HWND FindProcessCoreWindow() {
    struct SearchCtx {
        DWORD pid;
        HWND coreHwnd = nullptr;
        HWND fallbackHwnd = nullptr;
    } ctx{GetCurrentProcessId()};

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* c = reinterpret_cast<SearchCtx*>(lParam);
        DWORD winPid = 0;
        GetWindowThreadProcessId(hwnd, &winPid);

        // Check direct window or UWP child CoreWindow inside ApplicationFrameWindow
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, static_cast<int>(_countof(cls)));

        if (winPid == c->pid) {
            if (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
                c->coreHwnd = hwnd;
                return FALSE;
            }
            if (!c->fallbackHwnd && IsWindowVisible(hwnd)) {
                c->fallbackHwnd = hwnd;
            }
        } else if (wcscmp(cls, L"ApplicationFrameWindow") == 0) {
            HWND child = FindWindowExW(hwnd, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
            if (child) {
                DWORD childPid = 0;
                GetWindowThreadProcessId(child, &childPid);
                if (childPid == c->pid) {
                    c->coreHwnd = child;
                    return FALSE;
                }
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.coreHwnd ? ctx.coreHwnd : ctx.fallbackHwnd;
}

LRESULT CALLBACK DetourWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Capture RawInput mouse clicks for accurate CPS + CPS Limiter even when game locks cursor
    if (msg == WM_INPUT) {
        UINT size = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) == 0 &&
            size > 0 && size <= 256) {
            BYTE buf[256]{};
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) == size) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buf);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    USHORT flags = raw->data.mouse.usButtonFlags;
                    bool blockThisRaw = false;
                    if (flags & RI_MOUSE_LEFT_BUTTON_DOWN) {
                        g_lastRawLeftTime = GetTickCount64();
                        if (!TryAcceptClick(true)) {
                            blockThisRaw = true;
                        }
                    }
                    if (flags & RI_MOUSE_RIGHT_BUTTON_DOWN) {
                        g_lastRawRightTime = GetTickCount64();
                        if (!TryAcceptClick(false)) {
                            blockThisRaw = true;
                        }
                    }
                    if (blockThisRaw && !IsInteractiveOverlay()) {
                        return 0;
                    }
                }
            }
        }
    } else if (msg == WM_LBUTTONDOWN) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastBlockedLeftTime <= 25 && !IsInteractiveOverlay()) {
            return 0;
        }
        if (now - g_lastRawLeftTime > 15) {
            if (!TryAcceptClick(true) && !IsInteractiveOverlay()) {
                return 0;
            }
        }
    } else if (msg == WM_RBUTTONDOWN) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastBlockedRightTime <= 25 && !IsInteractiveOverlay()) {
            return 0;
        }
        if (now - g_lastRawRightTime > 15) {
            if (!TryAcceptClick(false) && !IsInteractiveOverlay()) {
                return 0;
            }
        }
    }

    // Menu toggle keys directly in WndProc
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        bool repeat = (lParam & (1 << 30)) != 0;
        if (!repeat) {
            if (wParam == VK_INSERT || wParam == VK_RSHIFT) {
                ULONGLONG now = GetTickCount64();
                if (now - g_lastMenuToggleMs.load() > 150) {
                    g_lastMenuToggleMs.store(now);
                    InputManager::ToggleMenu();
                }
                return 0;
            }
            if (wParam == VK_ESCAPE && IsInteractiveOverlay()) {
                g_menuOpen.store(false);
                g_hudEditMode.store(false);
                return 0;
            }
        }
    }

    if (IsInteractiveOverlay()) {
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
        }

        // Swallow mouse/keyboard/rawinput/pointer messages so Minecraft doesn't move camera or attack
        switch (msg) {
            case WM_INPUT:
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_RBUTTONDBLCLK:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
            case WM_CHAR:
            case WM_POINTERDOWN:
            case WM_POINTERUP:
            case WM_POINTERUPDATE:
            case WM_POINTERWHEEL:
                return 0;
            default:
                break;
        }
    }

    return CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
}

} // namespace

void InputManager::UpdateWindowAndHook() {
    if (g_coreHwnd && IsWindow(g_coreHwnd)) {
        if (!g_win32ImguiInit && ImGui::GetCurrentContext() != nullptr) {
            ImGui_ImplWin32_Init(g_coreHwnd);
            g_win32ImguiInit = true;
        }
        return;
    }

    HWND hwnd = FindProcessCoreWindow();
    if (!hwnd) return;

    WNDPROC prev = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(DetourWndProc)));
    if (prev) {
        g_coreHwnd = hwnd;
        g_origWndProc = prev;
        Logger::Info("Hooked UWP CoreWindow WndProc: hwnd=%p", hwnd);

        if (!g_win32ImguiInit && ImGui::GetCurrentContext() != nullptr) {
            ImGui_ImplWin32_Init(g_coreHwnd);
            g_win32ImguiInit = true;
        }
    }
}

void InputManager::Shutdown() {
    if (g_coreHwnd && g_origWndProc && IsWindow(g_coreHwnd)) {
        SetWindowLongPtrW(g_coreHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
    }
    if (g_win32ImguiInit) {
        ImGui_ImplWin32_Shutdown();
        g_win32ImguiInit = false;
    }
    g_coreHwnd = nullptr;
    g_origWndProc = nullptr;
}

bool InputManager::IsMenuOpen() {
    return g_menuOpen.load();
}

void InputManager::SetMenuOpen(bool open) {
    g_menuOpen.store(open);
    if (open) {
        g_hudEditMode.store(false);
    }
}

void InputManager::ToggleMenu() {
    if (g_hudEditMode.load()) {
        g_hudEditMode.store(false);
        g_menuOpen.store(true);
    } else {
        g_menuOpen.store(!g_menuOpen.load());
    }
}

bool InputManager::IsHudEditMode() {
    return g_hudEditMode.load();
}

void InputManager::SetHudEditMode(bool editing) {
    g_hudEditMode.store(editing);
    if (editing) {
        g_menuOpen.store(false);
    }
}

void InputManager::OnNewFrame(uint32_t backbufferWidth, uint32_t backbufferHeight) {
    UpdateWindowAndHook();

    // Hotkey fallback via GetAsyncKeyState (in case UWP CoreWindow routes keys differently)
    bool rShift = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
    bool ins = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    bool esc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;

    if ((rShift && !g_prevRShift) || (ins && !g_prevInsert)) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastMenuToggleMs.load() > 150) {
            g_lastMenuToggleMs.store(now);
            ToggleMenu();
        }
    }
    if (esc && !g_prevEscape && IsInteractiveOverlay()) {
        g_menuOpen.store(false);
        g_hudEditMode.store(false);
    }
    g_prevRShift = rShift;
    g_prevInsert = ins;
    g_prevEscape = esc;

    // Fallback CPS detection if RawInput/WM_LBUTTONDOWN weren't delivered
    bool lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    bool rmb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    ULONGLONG now = GetTickCount64();
    if (lmb && !g_prevLmb && (now - g_lastRawLeftTime > 30) && (now - g_lastBlockedLeftTime > 40)) {
        RecordClick(g_leftClicks);
    }
    if (rmb && !g_prevRmb && (now - g_lastRawRightTime > 30) && (now - g_lastBlockedRightTime > 40)) {
        RecordClick(g_rightClicks);
    }
    g_prevLmb = lmb;
    g_prevRmb = rmb;

    // ToggleSprint hotkey handling (logical state only, no key simulation)
    if (HudModule* sp = ModuleManager::FindByKey("toggle_sprint")) {
        if (sp->enabled && !sp->autoSprint && !IsInteractiveOverlay()) {
            bool canToggle = !sdk::GameSdk::HasScreenInfo() || sdk::GameSdk::IsHudScreen();
            bool keyDown = (GetAsyncKeyState(sp->sprintToggleKey) & 0x8000) != 0;
            if (canToggle && keyDown && !g_prevSprintToggleKey) {
                g_sprintToggled.store(!g_sprintToggled.load());
            }
            g_prevSprintToggleKey = keyDown;
        } else {
            g_prevSprintToggleKey = (GetAsyncKeyState(sp->sprintToggleKey) & 0x8000) != 0;
        }
    }

    if (ImGui::GetCurrentContext() == nullptr) return;

    ImGuiIO& io = ImGui::GetIO();
    bool interactive = IsInteractiveOverlay();
    io.MouseDrawCursor = interactive;

    if (interactive && g_coreHwnd && IsWindow(g_coreHwnd)) {
        // Release cursor clip while GUI is open so user can move mouse freely
        ClipCursor(nullptr);

        POINT pt{};
        if (GetCursorPos(&pt) && ScreenToClient(g_coreHwnd, &pt)) {
            RECT rc{};
            if (GetClientRect(g_coreHwnd, &rc)) {
                int cw = rc.right - rc.left;
                int ch = rc.bottom - rc.top;
                if (cw > 0 && ch > 0 && backbufferWidth > 0 && backbufferHeight > 0) {
                    float sx = static_cast<float>(backbufferWidth) / static_cast<float>(cw);
                    float sy = static_cast<float>(backbufferHeight) / static_cast<float>(ch);
                    io.AddMousePosEvent(static_cast<float>(pt.x) * sx, static_cast<float>(pt.y) * sy);
                }
            }
        }
        io.AddMouseButtonEvent(0, lmb);
        io.AddMouseButtonEvent(1, rmb);
    }
}

int InputManager::GetLeftCps() {
    return CountRecentClicks(g_leftClicks);
}

int InputManager::GetRightCps() {
    return CountRecentClicks(g_rightClicks);
}

bool InputManager::IsKeyDown(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

HWND InputManager::GetGameHwnd() {
    return g_coreHwnd;
}

bool InputManager::IsSprintToggled() {
    return g_sprintToggled.load();
}

bool InputManager::IsSprintSignalWanted() {
    HudModule* sp = ModuleManager::FindByKey("toggle_sprint");
    if (!sp || !sp->enabled) return false;
    if (IsInteractiveOverlay()) return false;
    if (sdk::GameSdk::HasScreenInfo() && !sdk::GameSdk::IsHudScreen()) return false;
    return sp->autoSprint ? true : g_sprintToggled.load();
}

} // namespace horizon
