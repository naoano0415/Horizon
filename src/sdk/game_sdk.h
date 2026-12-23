#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace horizon::sdk {

struct ItemSlotInfo {
    bool empty = true;
    std::string rawId;      // e.g. "arrow", "diamond_chestplate", "cobblestone"
    uint8_t count = 0;
    int32_t damage = 0;     // Current damage from CompoundTag "Damage"
    int32_t maxDamage = 0;  // Item::mMaxDamage (+0x150), 0 if non-damageable
};

struct InventorySnapshot {
    bool valid = false;
    std::array<ItemSlotInfo, 36> items{};   // 0..8 hotbar, 9..35 main inventory
    std::array<ItemSlotInfo, 4> armor{};    // 0=helmet, 1=chest, 2=legs, 3=boots
    int32_t totalArrows = 0;
};

struct PlayerListEntryInfo {
    std::string name;
    bool isLocal = false;
};

struct GameState {
    bool initialized = false;
    bool scanning = false;

    // Live game info
    std::string screenName = "Unknown";
    bool inWorld = false;
    bool hasPosition = false;
    float posX = 0.0f;
    float posY = 0.0f;
    float posZ = 0.0f;
    float speedBps = 0.0f;

    // Diagnostics for ClickGUI SDK tab
    uintptr_t moduleBase = 0;
    size_t moduleSize = 0;
    uintptr_t getPosHookAddr = 0;
    uintptr_t hudCheckHookAddr = 0;
    uintptr_t sprintHookAddr = 0;
    uintptr_t gammaOptionAddr = 0;
    float currentGamma = 0.0f;
    uintptr_t fovOptionAddr = 0;
    float currentFov = 0.0f;
    uintptr_t guiDataAddr = 0;
    float currentGuiScale = 0.0f;
    uintptr_t invHookAddr = 0;
    uintptr_t armorHookAddr = 0;
    uintptr_t timeHookAddr = 0;
    uintptr_t outlineHookAddr = 0;
    uint32_t invHookCalls = 0;
    uintptr_t lastPlayerAddr = 0;
    uint32_t getPosCalls = 0;
    uint32_t hudCheckCalls = 0;
    uint32_t sprintHookCalls = 0;
    uintptr_t lastPosObj = 0;
    uintptr_t lastScreenCtx = 0;
    std::string statusMessage = "Waiting...";
};

class GameSdk {
public:
    static void StartAsyncInit();
    static void RescanAsync();
    static void Shutdown();
    static GameState GetState();

    // Fast lock-free screen queries for input & render threads
    static bool HasScreenInfo();
    static bool IsHudScreen();
    static bool ShouldShowHud();

    // Fullbright control (writes FloatOption::mValue for gfx_gamma)
    static void UpdateFullbright(bool enabled, float targetGamma);

    // Zoom control (smoothly lowers FloatOption::mValue for gfx_field_of_view while held)
    static void UpdateZoom(bool enabled, bool zoomHeld, float targetFov, bool smooth, float dt);

    // GUI Scale control (directly updates GuiData float mGuiScale / mInvGuiScale / scaled size)
    static void UpdateGuiScale(bool enabled, float targetScale, uint32_t viewportW, uint32_t viewportH);

    // Live player inventory & armor snapshot for Armor HUD, Inventory HUD, Arrow Counter
    static InventorySnapshot GetInventory();

    // Time Changer (visual-only OverworldDimension::getTimeOfDay override)
    static void UpdateTimeChanger(bool enabled, float timeTicks);

    // Block Outline (native RenderDragon selection box color + optional fill overlay)
    static void UpdateBlockOutline(bool enabled, const float lineColor[4],
                                   bool fillEnabled, const float fillColor[4],
                                   bool rainbow);

    // Tablist (players in current world)
    static std::vector<PlayerListEntryInfo> GetPlayerList();
};

} // namespace horizon::sdk
