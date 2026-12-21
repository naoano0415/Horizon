#pragma once

#include "ui/hud.h"

#include <cstdint>
#include <string>
#include <vector>

namespace horizon {

enum class ModuleId {
    Watermark,
    FpsCounter,
    CpsCounter,
    Keystrokes,
    Clock,
    Coordinates,
    ScreenInfo,
    CpsLimiter,
    ToggleSprint,
    Fullbright,
    Zoom,
    ArmorHud,
    InventoryHud,
    ArrowCounter,
    GuiScale
};

enum class ModuleCategory {
    Hud,
    PvP,
    Utility
};

struct HudModule {
    ModuleId id;
    ModuleCategory category;
    std::string key;
    std::string name;
    std::string description;
    bool enabled = true;
    float posX = 18.0f;
    float posY = 18.0f;
    float scale = 1.0f;
    float bgAlpha = 0.62f;
    bool showBorder = true;
    bool hasHud = true;

    // Keystrokes-specific options
    bool showCpsInKeystrokes = true;
    bool showSpacebar = true;

    // CPS Limiter-specific options
    bool limitLeftCps = true;
    int maxLeftCps = 12;
    bool limitRightCps = false;
    int maxRightCps = 15;
    bool cpsLimitOnlyInGame = true;

    // ToggleSprint / AutoSprint-specific options
    bool autoSprint = false;         // false = Toggle Sprint, true = Auto Sprint
    int sprintToggleKey = 0xA2;      // VK_LCONTROL
    bool showSprintHud = true;

    // Fullbright-specific options
    float fullbrightGamma = 100.0f;  // 100.0 = 10000% brightness

    // Zoom-specific options
    int zoomKey = 'C';               // Default: hold C to zoom
    float zoomFov = 30.0f;           // Target FOV while zooming (10 - 60)
    bool smoothZoom = true;          // Smooth exponential FOV interpolation

    // Armor HUD-specific options
    bool armorHorizontal = false;    // false = Vertical stack, true = Horizontal row
    bool armorShowPercent = false;   // false = Raw durability (e.g. 478), true = Percentage (91%)
    bool armorShowEmpty = true;      // Show empty armor slot outlines outside edit mode

    // GUI Scale Changer-specific options
    float guiScaleValue = 1.50f;     // Minecraft GuiData float scale (0.50 - 4.00)
};

struct ClientTheme {
    float accentColor[4] = {0.98f, 0.22f, 0.38f, 1.00f}; // Flarial Crimson default
    float rounding = 10.0f;
    bool masterHudVisible = true;
    int hudFontStyle = 0;            // 0 = Modern (Segoe), 1 = Minecraft (Mojangles)
    bool hudTextShadow = true;       // Crisp Minecraft-style drop shadow
    bool hudAccentBar = true;        // Sleek left accent stripe on HUD pills
    float uiScale = 1.0f;            // User scale multiplier (0.8 - 1.4)
    int layoutVersion = 2;           // v2 = Minecraft-native distributed layout
};

class ModuleManager {
public:
    static void Init();
    static void ResetDefaults();
    static void ApplyDefaultLayout(uint32_t viewportWidth, uint32_t viewportHeight);
    static void SetNeedsLayoutFit(bool needed);
    static std::vector<HudModule>& GetModules();
    static HudModule* FindByKey(const std::string& key);
    static ClientTheme& GetTheme();

    static bool IsSnapEnabled();
    static void SetSnapEnabled(bool enabled);

    static void RenderHudModules(const FrameStats& stats, bool editMode);
};

} // namespace horizon
