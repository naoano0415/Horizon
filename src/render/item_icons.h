#pragma once

#include <imgui.h>

#include <string>

namespace horizon {

class ItemIcons {
public:
    // Get cached ImTextureID for a Minecraft item/block rawId (e.g. "arrow", "diamond_chestplate", "cobblestone").
    // Returns nullptr if no matching vanilla texture exists.
    static ImTextureID Get(const std::string& rawId);

    // Clear cache (called on shutdown)
    static void Clear();
};

} // namespace horizon
