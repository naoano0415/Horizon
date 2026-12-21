#pragma once

#include <imgui.h>

#include <cstdint>

namespace horizon {

enum class ModuleId;

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* title = nullptr;
    ImFont* small = nullptr;
    ImFont* hudModern = nullptr;
    ImFont* hudModernSmall = nullptr;
    ImFont* hudMinecraft = nullptr;
    ImFont* hudMinecraftSmall = nullptr;
    bool hasMinecraftFont = false;
};

struct ThemePreset {
    const char* name;
    float r;
    float g;
    float b;
};

class UiTheme {
public:
    static void LoadFonts();
    static void ApplyBaseStyle();
    static const UiFonts& Fonts();

    static ImFont* GetHudFont(bool small = false);
    static float ComputeAutoScale(uint32_t viewportHeight);

    // Color helpers
    static ImVec4 Accent(float alpha = 1.0f);
    static ImVec4 AccentBright(float alpha = 1.0f);
    static ImVec4 AccentDark(float alpha = 1.0f);
    static ImU32 ToU32(const ImVec4& c);
    static ImU32 ScaleAlpha(ImU32 col, float mul);

    // Presets
    static const ThemePreset* GetPresets(int& outCount);

    // Smooth frame-rate independent animation helpers
    static float ExpLerp(float current, float target, float speed, float dt);
    static float AnimFloat(ImGuiID id, float target, float speed = 14.0f);

    // Drawing helpers
    static void DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize,
                               const ImVec2& pos, ImU32 col, const char* text,
                               bool shadow = true, float shadowOffset = 1.5f);
    static void DrawHorizonLogo(ImDrawList* dl, const ImVec2& center, float radius,
                                float alpha = 1.0f);
    static void DrawNavIcon(ImDrawList* dl, int tabIndex, const ImVec2& center,
                            float size, ImU32 col);
    static void DrawModuleIcon(ImDrawList* dl, ModuleId id, const ImVec2& center,
                               float size, ImU32 col);
    static void DrawGlassPanel(ImDrawList* dl, const ImVec2& pMin, const ImVec2& pMax,
                               float rounding, float bgAlpha, bool showBorder,
                               bool accentBar, float alphaMul = 1.0f,
                               bool highlighted = false);

    // Flarial-style custom widgets
    static bool ToggleSwitch(const char* id, bool* value, float alphaMul = 1.0f);
    static bool SettingToggleRow(const char* label, const char* desc, bool* value,
                                 float alphaMul = 1.0f);
    static bool SliderFloat(const char* label, float* value, float minVal, float maxVal,
                            const char* fmt = "%.2f", float alphaMul = 1.0f);
    static bool SliderInt(const char* label, int* value, int minVal, int maxVal,
                          const char* suffix = "", float alphaMul = 1.0f);
    static bool SegmentedControl(const char* id, int* current, const char* const* labels,
                                 int count, float alphaMul = 1.0f);
    static bool PillButton(const char* label, const ImVec2& size, bool primary = false,
                           float alphaMul = 1.0f);
};

} // namespace horizon
