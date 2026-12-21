#pragma once

#include <cstdint>

namespace horizon {

class DxHook {
public:
    static bool Initialize();
    static void Shutdown();

    // Create a GPU texture from RGBA8 pixel data (returns ImTextureID, or nullptr on failure)
    static void* CreateTextureFromRgba(const uint8_t* rgba, uint32_t width, uint32_t height);
};

} // namespace horizon
