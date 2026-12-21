#pragma once

#include <cstdint>

namespace horizon {

struct FrameStats {
    const char* backendName = "Unknown";
    uint32_t width = 0;
    uint32_t height = 0;
    float fps = 0.0f;
};

class Hud {
public:
    static void ApplyStyle();
    static void UpdateAndRender(const FrameStats& stats);
    static void ToggleVisible();
    static bool IsVisible();
};

} // namespace horizon
