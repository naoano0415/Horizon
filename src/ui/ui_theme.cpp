#include "ui/ui_theme.h"

#include "core/logger.h"
#include "modules/module_manager.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace horizon {

namespace {

UiFonts g_fonts{};
std::unordered_map<ImGuiID, float> g_animValues;

constexpr ThemePreset kPresets[] = {
    {"Flarial Crimson", 0.98f, 0.22f, 0.38f},
    {"Horizon Dawn",    1.00f, 0.44f, 0.28f},
    {"Arctic Cyan",     0.22f, 0.74f, 0.97f},
    {"Amethyst",        0.66f, 0.34f, 0.96f},
    {"Emerald",         0.16f, 0.80f, 0.45f},
    {"Sakura",          0.96f, 0.45f, 0.71f},
};

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(_countof(buf)));
    if (len == 0 || len >= _countof(buf)) return {};
    std::wstring path(buf, len);
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0, pos);
}

ImFont* TryLoadFont(ImFontAtlas* atlas, const std::wstring& path, float sizePx,
                    int oversampleH = 3, int oversampleV = 2, bool pixelSnap = false) {
    if (!FileExistsW(path)) return nullptr;
    std::string utf8 = WideToUtf8(path);
    if (utf8.empty()) return nullptr;

    ImFontConfig cfg{};
    cfg.OversampleH = oversampleH;
    cfg.OversampleV = oversampleV;
    cfg.PixelSnapH = pixelSnap;
    return atlas->AddFontFromFileTTF(utf8.c_str(), sizePx, &cfg);
}

ImU32 LerpCol(ImU32 a, ImU32 b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    ImVec4 ca = ImGui::ColorConvertU32ToFloat4(a);
    ImVec4 cb = ImGui::ColorConvertU32ToFloat4(b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(
        ca.x + (cb.x - ca.x) * t,
        ca.y + (cb.y - ca.y) * t,
        ca.z + (cb.z - ca.z) * t,
        ca.w + (cb.w - ca.w) * t));
}

} // namespace

void UiTheme::LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    ImFontAtlas* atlas = io.Fonts;
    atlas->Clear();

    const std::wstring winFonts = L"C:\\Windows\\Fonts\\";
    const std::wstring segoeReg = winFonts + L"segoeui.ttf";
    const std::wstring segoeSemi = winFonts + L"seguisb.ttf";
    const std::wstring segoeBold = winFonts + L"segoeuib.ttf";
    const std::wstring bahn = winFonts + L"bahnschrift.ttf";

    const std::wstring primaryReg = FileExistsW(segoeSemi) ? segoeSemi : (FileExistsW(segoeReg) ? segoeReg : bahn);
    const std::wstring primaryBold = FileExistsW(segoeBold) ? segoeBold : (FileExistsW(bahn) ? bahn : primaryReg);

    g_fonts.regular = TryLoadFont(atlas, primaryReg, 18.5f, 3, 2, false);
    if (!g_fonts.regular) {
        g_fonts.regular = atlas->AddFontDefault();
        Logger::Info("UiTheme: using ImGui default fallback font");
    } else {
        Logger::Info("UiTheme: loaded crisp TrueType UI fonts");
    }

    g_fonts.bold = TryLoadFont(atlas, primaryBold, 19.0f, 3, 2, false);
    if (!g_fonts.bold) g_fonts.bold = g_fonts.regular;

    g_fonts.title = TryLoadFont(atlas, primaryBold, 27.0f, 3, 2, false);
    if (!g_fonts.title) g_fonts.title = g_fonts.bold;

    g_fonts.small = TryLoadFont(atlas, FileExistsW(segoeReg) ? segoeReg : primaryReg, 14.5f, 3, 2, false);
    if (!g_fonts.small) g_fonts.small = g_fonts.regular;

    g_fonts.hudModern = TryLoadFont(atlas, primaryBold, 20.0f, 3, 2, false);
    if (!g_fonts.hudModern) g_fonts.hudModern = g_fonts.bold;

    g_fonts.hudModernSmall = TryLoadFont(atlas, primaryReg, 14.5f, 3, 2, false);
    if (!g_fonts.hudModernSmall) g_fonts.hudModernSmall = g_fonts.small;

    // Try loading Minecraft's own Mojangles.ttf from the running game directory
    std::wstring exeDir = GetExeDirectory();
    if (!exeDir.empty()) {
        std::wstring mojangles = exeDir + L"\\data\\fonts\\Mojangles.ttf";
        if (FileExistsW(mojangles)) {
            g_fonts.hudMinecraft = TryLoadFont(atlas, mojangles, 18.0f, 2, 2, true);
            g_fonts.hudMinecraftSmall = TryLoadFont(atlas, mojangles, 13.0f, 2, 2, true);
            if (g_fonts.hudMinecraft) {
                g_fonts.hasMinecraftFont = true;
                Logger::Info("UiTheme: loaded Mojangles.ttf from Minecraft Education data/fonts");
            }
        }
    }

    if (!g_fonts.hudMinecraft) g_fonts.hudMinecraft = g_fonts.hudModern;
    if (!g_fonts.hudMinecraftSmall) g_fonts.hudMinecraftSmall = g_fonts.hudModernSmall;

    io.FontDefault = g_fonts.regular;
}

void UiTheme::ApplyBaseStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 10.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 6.0f;
    style.ScrollbarSize = 6.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 0.0f;
    style.FramePadding = ImVec2(10.0f, 7.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;

    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg]        = ImVec4(0.055f, 0.055f, 0.063f, 0.98f); // #0E0E10 neutral dark
    c[ImGuiCol_ChildBg]         = ImVec4(0.071f, 0.071f, 0.082f, 1.00f); // #121215
    c[ImGuiCol_PopupBg]         = ImVec4(0.071f, 0.071f, 0.082f, 0.98f);
    c[ImGuiCol_Border]          = ImVec4(1.00f, 1.00f, 1.00f, 0.07f);
    c[ImGuiCol_FrameBg]         = ImVec4(0.110f, 0.110f, 0.125f, 1.00f);
    c[ImGuiCol_FrameBgHovered]  = ImVec4(0.140f, 0.140f, 0.160f, 1.00f);
    c[ImGuiCol_FrameBgActive]   = ImVec4(0.170f, 0.170f, 0.195f, 1.00f);
    c[ImGuiCol_Button]          = ImVec4(0.120f, 0.120f, 0.138f, 1.00f);
    c[ImGuiCol_ButtonHovered]   = ImVec4(0.160f, 0.160f, 0.184f, 1.00f);
    c[ImGuiCol_ButtonActive]    = ImVec4(0.195f, 0.195f, 0.224f, 1.00f);
    c[ImGuiCol_ScrollbarBg]     = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_ScrollbarGrab]   = ImVec4(1.00f, 1.00f, 1.00f, 0.14f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(1.00f, 1.00f, 1.00f, 0.36f);
    c[ImGuiCol_Text]            = ImVec4(0.95f, 0.95f, 0.96f, 1.00f);
    c[ImGuiCol_TextDisabled]    = ImVec4(0.54f, 0.54f, 0.58f, 1.00f);
    c[ImGuiCol_Separator]       = ImVec4(1.00f, 1.00f, 1.00f, 0.07f);
}

const UiFonts& UiTheme::Fonts() {
    return g_fonts;
}

ImFont* UiTheme::GetHudFont(bool small) {
    const auto& theme = ModuleManager::GetTheme();
    if (theme.hudFontStyle == 1 && g_fonts.hasMinecraftFont) {
        return small ? g_fonts.hudMinecraftSmall : g_fonts.hudMinecraft;
    }
    return small ? g_fonts.hudModernSmall : g_fonts.hudModern;
}

float UiTheme::ComputeAutoScale(uint32_t viewportHeight) {
    float base = (viewportHeight > 0) ? (static_cast<float>(viewportHeight) / 1080.0f) : 1.0f;
    base = std::clamp(base, 0.78f, 1.45f);
    float user = std::clamp(ModuleManager::GetTheme().uiScale, 0.80f, 1.40f);
    return base * user;
}

ImVec4 UiTheme::Accent(float alpha) {
    const auto& t = ModuleManager::GetTheme();
    return ImVec4(t.accentColor[0], t.accentColor[1], t.accentColor[2], alpha);
}

ImVec4 UiTheme::AccentBright(float alpha) {
    const auto& t = ModuleManager::GetTheme();
    return ImVec4(
        std::min(1.0f, t.accentColor[0] * 1.18f + 0.08f),
        std::min(1.0f, t.accentColor[1] * 1.18f + 0.08f),
        std::min(1.0f, t.accentColor[2] * 1.18f + 0.08f),
        alpha);
}

ImVec4 UiTheme::AccentDark(float alpha) {
    const auto& t = ModuleManager::GetTheme();
    return ImVec4(
        t.accentColor[0] * 0.45f,
        t.accentColor[1] * 0.45f,
        t.accentColor[2] * 0.45f,
        alpha);
}

ImU32 UiTheme::ToU32(const ImVec4& c) {
    return ImGui::ColorConvertFloat4ToU32(c);
}

ImU32 UiTheme::ScaleAlpha(ImU32 col, float mul) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(col);
    v.w = std::clamp(v.w * mul, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(v);
}

const ThemePreset* UiTheme::GetPresets(int& outCount) {
    outCount = static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0]));
    return kPresets;
}

float UiTheme::ExpLerp(float current, float target, float speed, float dt) {
    if (std::fabs(target - current) < 0.002f) return target;
    float k = 1.0f - std::exp(-speed * std::clamp(dt, 0.0001f, 0.05f));
    float next = current + (target - current) * k;
    return (std::fabs(target - next) < 0.002f) ? target : next;
}

float UiTheme::AnimFloat(ImGuiID id, float target, float speed) {
    auto it = g_animValues.find(id);
    if (it == g_animValues.end()) {
        g_animValues[id] = target;
        return target;
    }
    it->second = ExpLerp(it->second, target, speed, ImGui::GetIO().DeltaTime);
    return it->second;
}

void UiTheme::DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize,
                             const ImVec2& pos, ImU32 col, const char* text,
                             bool shadow, float shadowOffset) {
    if (!text || text[0] == '\0') return;
    if (shadow) {
        ImVec4 cv = ImGui::ColorConvertU32ToFloat4(col);
        ImU32 sh = IM_COL32(0, 0, 0, static_cast<int>(cv.w * 195.0f));
        dl->AddText(font, fontSize, ImVec2(pos.x + shadowOffset, pos.y + shadowOffset), sh, text);
    }
    dl->AddText(font, fontSize, pos, col, text);
}

void UiTheme::DrawHorizonLogo(ImDrawList* dl, const ImVec2& center, float radius, float alpha) {
    ImU32 acc = ToU32(Accent(alpha));
    ImU32 accGlow = ToU32(Accent(0.22f * alpha));
    ImU32 accBright = ToU32(AccentBright(alpha));

    // Soft outer glow
    dl->AddCircleFilled(center, radius * 1.15f, accGlow, 28);

    // Rising sun semicircle above the horizon line
    float sunR = radius * 0.52f;
    ImVec2 sunCenter(center.x, center.y + radius * 0.14f);
    dl->PathClear();
    dl->PathArcTo(sunCenter, sunR, 3.1415926f, 6.2831853f, 20);
    dl->PathFillConvex(accBright);

    // Horizon bars (two clean sleek horizontal lines)
    float y1 = center.y + radius * 0.24f;
    float y2 = center.y + radius * 0.50f;
    dl->AddRectFilled(
        ImVec2(center.x - radius * 0.85f, y1 - 1.4f),
        ImVec2(center.x + radius * 0.85f, y1 + 1.4f),
        IM_COL32(248, 246, 255, static_cast<int>(245.0f * alpha)), 1.5f);
    dl->AddRectFilled(
        ImVec2(center.x - radius * 0.52f, y2 - 1.2f),
        ImVec2(center.x + radius * 0.52f, y2 + 1.2f),
        acc, 1.5f);
}

void UiTheme::DrawNavIcon(ImDrawList* dl, int tabIndex, const ImVec2& c, float s, ImU32 col) {
    float r = s * 0.5f;
    switch (tabIndex) {
        case 0: { // Modules: 2x2 rounded grid
            float b = s * 0.36f;
            float g = s * 0.14f;
            dl->AddRectFilled(ImVec2(c.x - b - g * 0.5f, c.y - b - g * 0.5f),
                              ImVec2(c.x - g * 0.5f, c.y - g * 0.5f), col, 2.0f);
            dl->AddRectFilled(ImVec2(c.x + g * 0.5f, c.y - b - g * 0.5f),
                              ImVec2(c.x + b + g * 0.5f, c.y - g * 0.5f), col, 2.0f);
            dl->AddRectFilled(ImVec2(c.x - b - g * 0.5f, c.y + g * 0.5f),
                              ImVec2(c.x - g * 0.5f, c.y + b + g * 0.5f), col, 2.0f);
            dl->AddRect(ImVec2(c.x + g * 0.5f, c.y + g * 0.5f),
                        ImVec2(c.x + b + g * 0.5f, c.y + b + g * 0.5f), col, 2.0f, 0, 1.6f);
            break;
        }
        case 1: { // Appearance: palette / sparkle diamond
            dl->AddCircle(c, r * 0.88f, col, 18, 1.6f);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.32f, c.y - r * 0.18f), 1.8f, col);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.08f, c.y - r * 0.36f), 1.8f, col);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.36f, c.y - r * 0.05f), 1.8f, col);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.05f, c.y + r * 0.32f), 2.2f, col);
            break;
        }
        case 2: { // SDK: microchip / terminal
            dl->AddRect(ImVec2(c.x - r * 0.78f, c.y - r * 0.65f),
                        ImVec2(c.x + r * 0.78f, c.y + r * 0.65f), col, 2.5f, 0, 1.6f);
            dl->AddLine(ImVec2(c.x - r * 0.38f, c.y - r * 0.18f),
                        ImVec2(c.x - r * 0.10f, c.y + r * 0.05f), col, 1.6f);
            dl->AddLine(ImVec2(c.x - r * 0.10f, c.y + r * 0.05f),
                        ImVec2(c.x - r * 0.38f, c.y + r * 0.28f), col, 1.6f);
            dl->AddLine(ImVec2(c.x + r * 0.06f, c.y + r * 0.26f),
                        ImVec2(c.x + r * 0.44f, c.y + r * 0.26f), col, 1.6f);
            break;
        }
        default: { // Settings: sliders
            float y1 = c.y - r * 0.42f;
            float y2 = c.y;
            float y3 = c.y + r * 0.42f;
            dl->AddLine(ImVec2(c.x - r * 0.8f, y1), ImVec2(c.x + r * 0.8f, y1), col, 1.5f);
            dl->AddLine(ImVec2(c.x - r * 0.8f, y2), ImVec2(c.x + r * 0.8f, y2), col, 1.5f);
            dl->AddLine(ImVec2(c.x - r * 0.8f, y3), ImVec2(c.x + r * 0.8f, y3), col, 1.5f);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.25f, y1), 2.5f, col);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.30f, y2), 2.5f, col);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.10f, y3), 2.5f, col);
            break;
        }
    }
}

void UiTheme::DrawModuleIcon(ImDrawList* dl, ModuleId id, const ImVec2& c, float s, ImU32 col) {
    float r = s * 0.46f;
    switch (id) {
        case ModuleId::Watermark: {
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.15f), r * 0.58f, 3.14159f, 6.28318f, 14);
            dl->PathFillConvex(col);
            dl->AddLine(ImVec2(c.x - r * 0.9f, c.y + r * 0.35f),
                        ImVec2(c.x + r * 0.9f, c.y + r * 0.35f), col, 1.8f);
            break;
        }
        case ModuleId::FpsCounter: {
            // Speedometer gauge arc + needle
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.18f), r * 0.85f, 3.3f, 6.12f, 16);
            dl->PathStroke(col, 0, 1.8f);
            dl->AddLine(ImVec2(c.x, c.y + r * 0.22f),
                        ImVec2(c.x + r * 0.55f, c.y - r * 0.35f), col, 1.8f);
            dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.22f), 2.0f, col);
            break;
        }
        case ModuleId::CpsCounter: {
            // Mouse icon
            dl->AddRect(ImVec2(c.x - r * 0.56f, c.y - r * 0.82f),
                        ImVec2(c.x + r * 0.56f, c.y + r * 0.82f), col, r * 0.48f, 0, 1.7f);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.82f), ImVec2(c.x, c.y - r * 0.10f), col, 1.5f);
            dl->AddLine(ImVec2(c.x - r * 0.54f, c.y - r * 0.10f),
                        ImVec2(c.x + r * 0.54f, c.y - r * 0.10f), col, 1.4f);
            break;
        }
        case ModuleId::Keystrokes: {
            // Mini WASD cluster
            float k = r * 0.54f;
            float g = 2.0f;
            dl->AddRect(ImVec2(c.x - k * 0.5f, c.y - k - g * 0.5f),
                        ImVec2(c.x + k * 0.5f, c.y - g * 0.5f), col, 2.0f, 0, 1.5f);
            dl->AddRect(ImVec2(c.x - k * 1.5f - g, c.y + g * 0.5f),
                        ImVec2(c.x - k * 0.5f - g, c.y + k + g * 0.5f), col, 2.0f, 0, 1.5f);
            dl->AddRectFilled(ImVec2(c.x - k * 0.5f, c.y + g * 0.5f),
                              ImVec2(c.x + k * 0.5f, c.y + k + g * 0.5f), col, 2.0f);
            dl->AddRect(ImVec2(c.x + k * 0.5f + g, c.y + g * 0.5f),
                        ImVec2(c.x + k * 1.5f + g, c.y + k + g * 0.5f), col, 2.0f, 0, 1.5f);
            break;
        }
        case ModuleId::Clock: {
            dl->AddCircle(c, r * 0.85f, col, 18, 1.7f);
            dl->AddLine(c, ImVec2(c.x, c.y - r * 0.48f), col, 1.6f);
            dl->AddLine(c, ImVec2(c.x + r * 0.40f, c.y + r * 0.15f), col, 1.6f);
            break;
        }
        case ModuleId::Coordinates: {
            // Compass diamond
            dl->AddCircle(c, r * 0.84f, col, 18, 1.6f);
            ImVec2 pts[4] = {
                ImVec2(c.x, c.y - r * 0.55f),
                ImVec2(c.x + r * 0.25f, c.y),
                ImVec2(c.x, c.y + r * 0.55f),
                ImVec2(c.x - r * 0.25f, c.y),
            };
            dl->AddConvexPolyFilled(pts, 4, col);
            break;
        }
        case ModuleId::ScreenInfo: {
            dl->AddRect(ImVec2(c.x - r * 0.85f, c.y - r * 0.65f),
                        ImVec2(c.x + r * 0.85f, c.y + r * 0.38f), col, 2.5f, 0, 1.6f);
            dl->AddLine(ImVec2(c.x - r * 0.35f, c.y + r * 0.72f),
                        ImVec2(c.x + r * 0.35f, c.y + r * 0.72f), col, 1.7f);
            dl->AddLine(ImVec2(c.x, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.72f), col, 1.7f);
            break;
        }
        case ModuleId::CpsLimiter: {
            // Shield outline
            ImVec2 pts[5] = {
                ImVec2(c.x, c.y - r * 0.88f),
                ImVec2(c.x + r * 0.72f, c.y - r * 0.52f),
                ImVec2(c.x + r * 0.58f, c.y + r * 0.35f),
                ImVec2(c.x, c.y + r * 0.88f),
                ImVec2(c.x - r * 0.58f, c.y + r * 0.35f),
            };
            dl->AddPolyline(pts, 5, col, ImDrawFlags_Closed, 1.7f);
            dl->AddLine(ImVec2(c.x - r * 0.28f, c.y), ImVec2(c.x + r * 0.28f, c.y), col, 1.8f);
            break;
        }
        case ModuleId::ToggleSprint: {
            // Lightning bolt
            ImVec2 p1(c.x + r * 0.12f, c.y - r * 0.88f);
            ImVec2 p2(c.x - r * 0.48f, c.y + r * 0.08f);
            ImVec2 p3(c.x + r * 0.05f, c.y + r * 0.08f);
            ImVec2 p4(c.x - r * 0.16f, c.y + r * 0.88f);
            ImVec2 p5(c.x + r * 0.50f, c.y - r * 0.12f);
            ImVec2 p6(c.x - r * 0.02f, c.y - r * 0.12f);
            dl->AddTriangleFilled(p1, p2, p3, col);
            dl->AddTriangleFilled(p4, p5, p6, col);
            break;
        }
        case ModuleId::Fullbright: {
            // Radiant sun icon
            dl->AddCircleFilled(c, r * 0.42f, col, 16);
            for (int i = 0; i < 8; ++i) {
                float a = static_cast<float>(i) * 0.78539816f;
                float cs = std::cos(a);
                float sn = std::sin(a);
                dl->AddLine(
                    ImVec2(c.x + cs * r * 0.62f, c.y + sn * r * 0.62f),
                    ImVec2(c.x + cs * r * 0.95f, c.y + sn * r * 0.95f),
                    col, 1.7f);
            }
            break;
        }
        case ModuleId::Zoom: {
            // Magnifying glass icon
            ImVec2 lens(c.x - r * 0.16f, c.y - r * 0.16f);
            float lensR = r * 0.56f;
            dl->AddCircle(lens, lensR, col, 18, 1.8f);
            dl->AddLine(
                ImVec2(lens.x + lensR * 0.72f, lens.y + lensR * 0.72f),
                ImVec2(c.x + r * 0.85f, c.y + r * 0.85f),
                col, 2.2f);
            break;
        }
        case ModuleId::ArmorHud: {
            // Chestplate silhouette
            dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y - r * 0.65f),
                              ImVec2(c.x + r * 0.85f, c.y - r * 0.10f), col, 2.0f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.50f, c.y - r * 0.18f),
                              ImVec2(c.x + r * 0.50f, c.y + r * 0.76f), col, 2.0f);
            break;
        }
        case ModuleId::InventoryHud: {
            // 3x3 mini inventory grid
            float cell = r * 0.44f;
            float g = r * 0.16f;
            float step = cell + g;
            for (int ry = -1; ry <= 1; ++ry) {
                for (int rx = -1; rx <= 1; ++rx) {
                    ImVec2 p(c.x + rx * step - cell * 0.5f, c.y + ry * step - cell * 0.5f);
                    dl->AddRect(p, ImVec2(p.x + cell, p.y + cell), col, 1.2f, 0, 1.3f);
                }
            }
            break;
        }
        case ModuleId::ArrowCounter: {
            // Diagonal arrow
            ImVec2 tail(c.x - r * 0.72f, c.y + r * 0.72f);
            ImVec2 tip(c.x + r * 0.72f, c.y - r * 0.72f);
            dl->AddLine(tail, tip, col, 1.8f);
            dl->AddLine(tip, ImVec2(tip.x - r * 0.62f, tip.y), col, 1.8f);
            dl->AddLine(tip, ImVec2(tip.x, tip.y + r * 0.62f), col, 1.8f);
            break;
        }
        case ModuleId::GuiScale: {
            // Outer frame + diagonal resize arrows
            dl->AddRect(ImVec2(c.x - r * 0.84f, c.y - r * 0.72f),
                        ImVec2(c.x + r * 0.84f, c.y + r * 0.72f), col, 2.2f, 0, 1.6f);
            ImVec2 p1(c.x - r * 0.44f, c.y + r * 0.36f);
            ImVec2 p2(c.x + r * 0.44f, c.y - r * 0.36f);
            dl->AddLine(p1, p2, col, 1.6f);
            dl->AddLine(p2, ImVec2(p2.x - r * 0.34f, p2.y), col, 1.6f);
            dl->AddLine(p2, ImVec2(p2.x, p2.y + r * 0.30f), col, 1.6f);
            dl->AddLine(p1, ImVec2(p1.x + r * 0.34f, p1.y), col, 1.6f);
            dl->AddLine(p1, ImVec2(p1.x, p1.y - r * 0.30f), col, 1.6f);
            break;
        }
        case ModuleId::TimeChanger: {
            // Crescent moon + small sun dot
            dl->AddCircle(c, r * 0.78f, col, 18, 1.7f);
            dl->AddLine(c, ImVec2(c.x, c.y - r * 0.48f), col, 1.6f);
            dl->AddLine(c, ImVec2(c.x + r * 0.42f, c.y - r * 0.10f), col, 1.6f);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.65f, c.y - r * 0.65f), r * 0.22f, col, 12);
            break;
        }
        case ModuleId::BlockOutline: {
            // 3D wireframe cube
            float b = r * 0.64f;
            float off = r * 0.28f;
            dl->AddRect(ImVec2(c.x - b, c.y - b + off), ImVec2(c.x + b - off, c.y + b), col, 1.0f, 0, 1.6f);
            dl->AddRect(ImVec2(c.x - b + off, c.y - b), ImVec2(c.x + b, c.y + b - off), col, 1.0f, 0, 1.3f);
            dl->AddLine(ImVec2(c.x - b, c.y - b + off), ImVec2(c.x - b + off, c.y - b), col, 1.3f);
            dl->AddLine(ImVec2(c.x + b - off, c.y - b + off), ImVec2(c.x + b, c.y - b), col, 1.3f);
            dl->AddLine(ImVec2(c.x + b - off, c.y + b), ImVec2(c.x + b, c.y + b - off), col, 1.3f);
            break;
        }
        case ModuleId::Tablist: {
            // Horizontal player rows
            float w = r * 0.85f;
            dl->AddRect(ImVec2(c.x - w, c.y - r * 0.76f), ImVec2(c.x + w, c.y + r * 0.76f), col, 2.0f, 0, 1.6f);
            dl->AddLine(ImVec2(c.x - w * 0.65f, c.y - r * 0.30f), ImVec2(c.x + w * 0.65f, c.y - r * 0.30f), col, 1.6f);
            dl->AddLine(ImVec2(c.x - w * 0.65f, c.y + r * 0.05f), ImVec2(c.x + w * 0.65f, c.y + r * 0.05f), col, 1.6f);
            dl->AddLine(ImVec2(c.x - w * 0.65f, c.y + r * 0.40f), ImVec2(c.x + w * 0.45f, c.y + r * 0.40f), col, 1.6f);
            break;
        }
    }
}

void UiTheme::DrawGlassPanel(ImDrawList* dl, const ImVec2& pMin, const ImVec2& pMax,
                             float rounding, float bgAlpha, bool showBorder,
                             bool accentBar, float alphaMul, bool highlighted) {
    float effBg = std::clamp(bgAlpha, 0.0f, 1.0f) * alphaMul;

    // Clean neutral dark flat panel
    dl->AddRectFilled(pMin, pMax,
                      IM_COL32(10, 10, 12, static_cast<int>(effBg * 255.0f)), rounding);

    // Optional crisp left accent bar
    if (accentBar) {
        float h = pMax.y - pMin.y;
        float pad = std::clamp(h * 0.20f, 4.0f, 7.0f);
        dl->AddRectFilled(
            ImVec2(pMin.x + 2.5f, pMin.y + pad),
            ImVec2(pMin.x + 5.0f, pMax.y - pad),
            ToU32(Accent(0.95f * alphaMul)), 1.5f);
    }

    // Hairline flat border
    if (showBorder || highlighted) {
        ImU32 borderCol = highlighted
            ? ToU32(Accent(0.95f * alphaMul))
            : IM_COL32(255, 255, 255, static_cast<int>(24.0f * alphaMul));
        dl->AddRect(pMin, pMax, borderCol, rounding, 0, highlighted ? 1.6f : 1.0f);
    }
}

bool UiTheme::ToggleSwitch(const char* id, bool* value, float alphaMul) {
    ImGui::PushID(id);
    const float w = 40.0f;
    const float h = 22.0f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton("##toggle", ImVec2(w, h));
    if (pressed) {
        *value = !(*value);
    }
    bool hovered = ImGui::IsItemHovered();

    ImGuiID animId = ImGui::GetItemID();
    float t = AnimFloat(animId, *value ? 1.0f : 0.0f, 18.0f);
    float hov = AnimFloat(animId ^ 0x55AA3311u, hovered ? 1.0f : 0.0f, 16.0f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pMax(p.x + w, p.y + h);
    float r = h * 0.5f;

    ImU32 offBg = IM_COL32(44, 44, 56, static_cast<int>(245.0f * alphaMul));
    ImU32 onBg = ToU32(Accent(0.96f * alphaMul));
    ImU32 trackCol = LerpCol(offBg, onBg, t);

    dl->AddRectFilled(p, pMax, trackCol, r);
    if (hov > 0.02f) {
        dl->AddRect(p, pMax,
                    IM_COL32(255, 255, 255, static_cast<int>(38.0f * hov * alphaMul)),
                    r, 0, 1.0f);
    }

    // Crisp flat sliding knob
    float knobR = (h - 6.0f) * 0.5f;
    float knobX = p.x + r + t * (w - h);
    float knobY = p.y + r;
    dl->AddCircleFilled(ImVec2(knobX, knobY), knobR,
                        IM_COL32(250, 250, 255, static_cast<int>(255.0f * alphaMul)), 18);

    ImGui::PopID();
    return pressed;
}

bool UiTheme::SettingToggleRow(const char* label, const char* desc, bool* value, float alphaMul) {
    ImGui::PushID(label);
    float availW = ImGui::GetContentRegionAvail().x;
    float rowH = (desc && desc[0] != '\0') ? 52.0f : 40.0f;

    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 pMax(p.x + availW, p.y + rowH);
    bool hovered = ImGui::IsMouseHoveringRect(p, pMax) && ImGui::IsWindowHovered();
    float hov = AnimFloat(ImGui::GetID("##rowhov"), hovered ? 1.0f : 0.0f, 16.0f);

    dl->AddRectFilled(p, pMax,
                      IM_COL32(static_cast<int>(24.0f + 6.0f * hov),
                               static_cast<int>(24.0f + 6.0f * hov),
                               static_cast<int>(28.0f + 6.0f * hov),
                               static_cast<int>(245.0f * alphaMul)), 7.0f);
    dl->AddRect(p, pMax,
                IM_COL32(255, 255, 255, static_cast<int>((14.0f + 14.0f * hov) * alphaMul)), 7.0f);

    // Label & optional description
    float textX = p.x + 14.0f;
    if (desc && desc[0] != '\0') {
        dl->AddText(g_fonts.bold, g_fonts.bold->FontSize * 0.90f,
                    ImVec2(textX, p.y + 8.0f),
                    IM_COL32(244, 244, 250, static_cast<int>(255.0f * alphaMul)), label);
        dl->AddText(g_fonts.small, g_fonts.small->FontSize * 0.96f,
                    ImVec2(textX, p.y + 28.0f),
                    IM_COL32(142, 142, 162, static_cast<int>(235.0f * alphaMul)), desc);
    } else {
        float ty = p.y + (rowH - g_fonts.regular->FontSize * 0.94f) * 0.5f;
        dl->AddText(g_fonts.regular, g_fonts.regular->FontSize * 0.94f,
                    ImVec2(textX, ty),
                    IM_COL32(244, 244, 250, static_cast<int>(255.0f * alphaMul)), label);
    }

    // Place toggle on the right
    ImGui::SetCursorScreenPos(ImVec2(pMax.x - 54.0f, p.y + (rowH - 22.0f) * 0.5f));
    bool changed = ToggleSwitch("##sw", value, alphaMul);

    // Advance cursor below row
    ImGui::SetCursorScreenPos(ImVec2(p.x, pMax.y + 6.0f));
    ImGui::Dummy(ImVec2(availW, 0.0f));
    ImGui::PopID();
    return changed;
}

bool UiTheme::SliderFloat(const char* label, float* value, float minVal, float maxVal,
                          const char* fmt, float alphaMul) {
    ImGui::PushID(label);
    float availW = ImGui::GetContentRegionAvail().x;
    const float rowH = 52.0f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 pMax(p.x + availW, p.y + rowH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p, pMax, IM_COL32(24, 24, 28, static_cast<int>(245.0f * alphaMul)), 7.0f);
    dl->AddRect(p, pMax, IM_COL32(255, 255, 255, static_cast<int>(14.0f * alphaMul)), 7.0f);

    // Top row: label left, formatted value right
    dl->AddText(g_fonts.regular, g_fonts.regular->FontSize * 0.92f,
                ImVec2(p.x + 14.0f, p.y + 8.0f),
                IM_COL32(242, 242, 248, static_cast<int>(255.0f * alphaMul)), label);

    char valBuf[32]{};
    snprintf(valBuf, sizeof(valBuf), fmt, *value);
    ImVec2 valSz = g_fonts.bold->CalcTextSizeA(g_fonts.bold->FontSize * 0.86f, FLT_MAX, 0.0f, valBuf);
    dl->AddText(g_fonts.bold, g_fonts.bold->FontSize * 0.86f,
                ImVec2(pMax.x - 14.0f - valSz.x, p.y + 8.0f),
                ToU32(AccentBright(alphaMul)), valBuf);

    // Track area
    float trackX1 = p.x + 14.0f;
    float trackX2 = pMax.x - 14.0f;
    float trackW = std::max(40.0f, trackX2 - trackX1);
    float trackY = p.y + 36.0f;

    ImGui::SetCursorScreenPos(ImVec2(trackX1 - 6.0f, trackY - 10.0f));
    ImGui::InvisibleButton("##slider", ImVec2(trackW + 12.0f, 20.0f));

    bool active = ImGui::IsItemActive();
    bool hovered = ImGui::IsItemHovered();
    bool changed = false;
    if (active) {
        float mouseX = ImGui::GetIO().MousePos.x;
        float tNew = std::clamp((mouseX - trackX1) / trackW, 0.0f, 1.0f);
        float newVal = minVal + tNew * (maxVal - minVal);
        if (std::fabs(newVal - *value) > 0.0001f) {
            *value = newVal;
            changed = true;
        }
    }

    float norm = (maxVal > minVal) ? std::clamp((*value - minVal) / (maxVal - minVal), 0.0f, 1.0f) : 0.0f;
    // Track 1:1 while dragging so slider feels crisp and responsive, animate only on external changes
    float visualNorm = active ? norm : AnimFloat(ImGui::GetItemID(), norm, 28.0f);
    if (active) {
        g_animValues[ImGui::GetItemID()] = norm;
    }
    float hovAnim = AnimFloat(ImGui::GetItemID() ^ 0x993311u, (hovered || active) ? 1.0f : 0.0f, 18.0f);

    // Flat track background
    dl->AddRectFilled(ImVec2(trackX1, trackY - 2.5f), ImVec2(trackX2, trackY + 2.5f),
                      IM_COL32(46, 46, 60, static_cast<int>(240.0f * alphaMul)), 2.5f);
    // Filled accent track
    float fillX = trackX1 + trackW * visualNorm;
    if (fillX > trackX1 + 2.0f) {
        dl->AddRectFilled(ImVec2(trackX1, trackY - 2.5f), ImVec2(fillX, trackY + 2.5f),
                          ToU32(Accent(0.96f * alphaMul)), 2.5f);
    }

    // Crisp flat thumb
    float thumbR = 6.0f + 1.2f * hovAnim;
    dl->AddCircleFilled(ImVec2(fillX, trackY), thumbR,
                        IM_COL32(252, 252, 255, static_cast<int>(255.0f * alphaMul)), 18);

    ImGui::SetCursorScreenPos(ImVec2(p.x, pMax.y + 6.0f));
    ImGui::Dummy(ImVec2(availW, 0.0f));
    ImGui::PopID();
    return changed;
}

bool UiTheme::SliderInt(const char* label, int* value, int minVal, int maxVal,
                        const char* suffix, float alphaMul) {
    float f = static_cast<float>(*value);
    char fmt[32]{};
    snprintf(fmt, sizeof(fmt), "%%.0f%s", suffix ? suffix : "");
    bool changed = SliderFloat(label, &f, static_cast<float>(minVal), static_cast<float>(maxVal), fmt, alphaMul);
    int rounded = std::clamp(static_cast<int>(std::round(f)), minVal, maxVal);
    if (rounded != *value) {
        *value = rounded;
        return true;
    }
    return changed;
}

bool UiTheme::SegmentedControl(const char* id, int* current, const char* const* labels,
                               int count, float alphaMul) {
    if (count <= 0) return false;
    ImGui::PushID(id);
    float availW = ImGui::GetContentRegionAvail().x;
    const float h = 34.0f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 pMax(p.x + availW, p.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p, pMax, IM_COL32(22, 22, 26, static_cast<int>(245.0f * alphaMul)), 6.0f);
    dl->AddRect(p, pMax, IM_COL32(255, 255, 255, static_cast<int>(16.0f * alphaMul)), 6.0f);

    float pad = 3.0f;
    float segW = (availW - pad * 2.0f) / static_cast<float>(count);
    float clampedCur = static_cast<float>(std::clamp(*current, 0, count - 1));
    float animIdx = std::clamp(AnimFloat(ImGui::GetID("##seg_ind"), clampedCur, 20.0f), 0.0f, static_cast<float>(count - 1));

    // Clean flat sliding indicator
    ImVec2 indMin(p.x + pad + animIdx * segW, p.y + pad);
    ImVec2 indMax(indMin.x + segW, pMax.y - pad);
    dl->AddRectFilled(indMin, indMax, ToU32(Accent(0.92f * alphaMul)), 5.0f);

    bool changed = false;
    for (int i = 0; i < count; ++i) {
        ImVec2 sMin(p.x + pad + static_cast<float>(i) * segW, p.y + pad);
        ImGui::SetCursorScreenPos(sMin);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(segW, h - pad * 2.0f))) {
            if (*current != i) {
                *current = i;
                changed = true;
            }
        }
        ImGui::PopID();

        bool sel = (*current == i);
        ImFont* f = sel ? g_fonts.bold : g_fonts.regular;
        float fSize = f->FontSize * 0.88f;
        ImVec2 tSz = f->CalcTextSizeA(fSize, FLT_MAX, 0.0f, labels[i]);
        ImVec2 tPos(sMin.x + (segW - tSz.x) * 0.5f, p.y + (h - tSz.y) * 0.5f);
        ImU32 tCol = sel
            ? IM_COL32(255, 255, 255, static_cast<int>(255.0f * alphaMul))
            : IM_COL32(168, 168, 188, static_cast<int>(235.0f * alphaMul));
        dl->AddText(f, fSize, tPos, tCol, labels[i]);
    }

    ImGui::SetCursorScreenPos(ImVec2(p.x, pMax.y + 8.0f));
    ImGui::Dummy(ImVec2(availW, 0.0f));
    ImGui::PopID();
    return changed;
}

bool UiTheme::PillButton(const char* label, const ImVec2& size, bool primary, float alphaMul) {
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##btn", size);
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();

    float hov = AnimFloat(ImGui::GetItemID(), hovered ? 1.0f : 0.0f, 18.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pMax(p.x + size.x, p.y + size.y);
    float r = 7.0f;

    if (primary) {
        ImU32 base = ToU32(Accent((held ? 0.82f : 0.94f) * alphaMul));
        ImU32 brt = ToU32(AccentBright(0.98f * alphaMul));
        dl->AddRectFilled(p, pMax, LerpCol(base, brt, hov), r);
    } else {
        ImU32 base = IM_COL32(30, 30, 36, static_cast<int>(240.0f * alphaMul));
        ImU32 brt = IM_COL32(42, 42, 50, static_cast<int>(250.0f * alphaMul));
        dl->AddRectFilled(p, pMax, LerpCol(base, brt, hov), r);
        dl->AddRect(p, pMax,
                    IM_COL32(255, 255, 255, static_cast<int>((16.0f + 24.0f * hov) * alphaMul)), r);
    }

    ImFont* f = primary ? g_fonts.bold : g_fonts.regular;
    float fSize = f->FontSize * 0.88f;
    ImVec2 tSz = f->CalcTextSizeA(fSize, FLT_MAX, 0.0f, label);
    dl->AddText(f, fSize,
                ImVec2(p.x + (size.x - tSz.x) * 0.5f, p.y + (size.y - tSz.y) * 0.5f),
                IM_COL32(250, 250, 255, static_cast<int>(255.0f * alphaMul)), label);

    ImGui::PopID();
    return clicked;
}

} // namespace horizon
