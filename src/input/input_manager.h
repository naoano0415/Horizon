#pragma once

#include <windows.h>

#include <cstdint>

namespace horizon {

class InputManager {
public:
    static void UpdateWindowAndHook();
    static void Shutdown();

    static bool IsMenuOpen();
    static void SetMenuOpen(bool open);
    static void ToggleMenu();

    static bool IsHudEditMode();
    static void SetHudEditMode(bool editing);

    // Syncs mouse coordinates (DPI-aware) and hotkeys each frame
    static void OnNewFrame(uint32_t backbufferWidth, uint32_t backbufferHeight);

    static int GetLeftCps();
    static int GetRightCps();
    static bool IsKeyDown(int vk);
    static HWND GetGameHwnd();

    // ToggleSprint / AutoSprint logical state (no key simulation)
    static bool IsSprintToggled();
    static bool IsSprintSignalWanted();
};

} // namespace horizon
