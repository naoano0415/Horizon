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
    GuiScale,
    TimeChanger,
    BlockOutline,
    Tablist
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
    float bgAlpha = 0.48f;
    bool showBorder = false;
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

    // Time Changer-specific options
    float timeValue = 6000.0f;       // 0=Sunrise, 6000=Noon, 12000=Sunset, 18000=Midnight

    // Block Outline-specific options
    float outlineColor[4] = {0.22f, 0.74f, 0.97f, 0.95f}; // Line RGBA
    bool outlineFill = true;         // Render translucent fill overlay on selected block
    float outlineFillColor[4] = {0.22f, 0.74f, 0.97f, 0.28f}; // Fill RGBA
    bool outlineRainbow = false;     // Chroma rainbow mode

    // Tablist-specific options
    bool tablistShowFooter = true;   // Show FPS & XYZ in Tablist footer
};

struct ClientTheme {
    float accentColor[4] = {0.92f, 0.25f, 0.35f, 1.00f};
    float rounding = 4.0f;
    bool masterHudVisible = true;
    int hudFontStyle = 0;            // 0 = Modern (Segoe), 1 = Minecraft (Mojangles)
    bool hudTextShadow = true;       // Crisp Minecraft-style drop shadow
    bool hudAccentBar = false;       // Optional left accent stripe on HUD panels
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
