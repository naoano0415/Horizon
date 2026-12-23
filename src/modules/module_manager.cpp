#include "modules/module_manager.h"

#include "input/input_manager.h"
#include "render/item_icons.h"
#include "sdk/game_sdk.h"
#include "ui/ui_theme.h"

#include <imgui.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace horizon {

namespace {

std::vector<HudModule> g_modules;
ClientTheme g_theme;

bool g_needsLayoutFit = true;
bool g_forceSyncWindowPos = false;
bool g_snapEnabled = true;

// Smooth HUD visibility fade
float g_hudAlpha = 0.0f;
float g_tablistAnim = 0.0f;

// Smooth keystroke press fade [W, A, S, D, LMB, RMB, SPACE]
float g_keyAnim[7]{};
float g_sprintAnim = 0.0f;

// Active snap guide lines for HUD editor
bool g_snapGuideX = false;
float g_snapGuideXPos = 0.0f;
bool g_snapGuideY = false;
float g_snapGuideYPos = 0.0f;

ImVec2 MeasureText(ImFont* font, float size, const char* text) {
    if (!font || !text || text[0] == '\0') return ImVec2(0.0f, 0.0f);
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void DrawKeyBox(ImDrawList* dl, const ImVec2& pos, const ImVec2& size, const char* label,
                const char* subLabel, bool isSpacebar, float anim, float bgAlpha,
                float rounding, bool showBorder, float uiScale, float alphaMul) {
    ImVec2 pMin = pos;
    ImVec2 pMax(pos.x + size.x, pos.y + size.y);

    // Clean Flarial-style flat matte fill -> crisp accent fill on press (no muddy shadow/inset jitter)
    ImVec4 baseBg(0.059f, 0.059f, 0.078f, std::clamp(bgAlpha, 0.12f, 0.92f));
    ImVec4 activeBg = UiTheme::Accent(std::clamp(bgAlpha + 0.26f, 0.78f, 0.96f));
    ImVec4 bg(
        baseBg.x + (activeBg.x - baseBg.x) * anim,
        baseBg.y + (activeBg.y - baseBg.y) * anim,
        baseBg.z + (activeBg.z - baseBg.z) * anim,
        (baseBg.w + (activeBg.w - baseBg.w) * anim) * alphaMul);

    dl->AddRectFilled(pMin, pMax, UiTheme::ToU32(bg), rounding);

    // Subtle flat hairline border
    if (showBorder || anim > 0.05f) {
        ImVec4 br = anim > 0.05f
            ? UiTheme::AccentBright((0.40f + 0.55f * anim) * alphaMul)
            : ImVec4(1.0f, 1.0f, 1.0f, 0.10f * alphaMul);
        dl->AddRect(pMin, pMax, UiTheme::ToU32(br), rounding, 0, 1.0f);
    }

    bool shadow = g_theme.hudTextShadow;
    ImFont* mainFont = UiTheme::GetHudFont(false);
    ImFont* smallFont = UiTheme::GetHudFont(true);
    float mainSz = mainFont->FontSize * 0.90f * uiScale;
    float subSz = smallFont->FontSize * 0.80f * uiScale;

    if (isSpacebar) {
        float barW = (pMax.x - pMin.x) * 0.44f;
        float barH = std::max(2.0f, 2.5f * uiScale);
        float cx = (pMin.x + pMax.x) * 0.5f;
        float cy = (pMin.y + pMax.y) * 0.5f;
        dl->AddRectFilled(
            ImVec2(cx - barW * 0.5f, cy - barH * 0.5f),
            ImVec2(cx + barW * 0.5f, cy + barH * 0.5f),
            IM_COL32(248, 248, 255, static_cast<int>(245.0f * alphaMul)), barH * 0.5f);
        return;
    }

    ImVec2 textSize = MeasureText(mainFont, mainSz, label);
    ImU32 mainTextCol = UiTheme::ScaleAlpha(IM_COL32(250, 250, 255, 255), alphaMul);
    if (subLabel && subLabel[0] != '\0') {
        ImVec2 subSize = MeasureText(smallFont, subSz, subLabel);
        float totalH = textSize.y + subSize.y * 0.85f;
        float startY = pMin.y + ((pMax.y - pMin.y) - totalH) * 0.5f;
        ImVec2 p1(pMin.x + ((pMax.x - pMin.x) - textSize.x) * 0.5f, startY - 1.0f);
        ImVec2 p2(pMin.x + ((pMax.x - pMin.x) - subSize.x) * 0.5f, startY + textSize.y - 2.0f);
        UiTheme::DrawShadowText(dl, mainFont, mainSz, p1, mainTextCol, label, shadow, 1.2f * uiScale);
        ImU32 subTextCol = UiTheme::ScaleAlpha(
            anim > 0.4f ? IM_COL32(255, 255, 255, 235) : IM_COL32(190, 190, 210, 220), alphaMul);
        UiTheme::DrawShadowText(dl, smallFont, subSz, p2, subTextCol, subLabel, shadow, 1.0f * uiScale);
    } else {
        ImVec2 p(pMin.x + ((pMax.x - pMin.x) - textSize.x) * 0.5f,
                 pMin.y + ((pMax.y - pMin.y) - textSize.y) * 0.5f);
        UiTheme::DrawShadowText(dl, mainFont, mainSz, p, mainTextCol, label, shadow, 1.2f * uiScale);
    }
}

void DrawPillHud(ImDrawList* dl, const ImVec2& origin, const ImVec2& size, const HudModule& mod,
                 bool highlighted, float uiScale, float alphaMul) {
    float r = std::clamp(g_theme.rounding, 0.0f, 14.0f) * uiScale;
    UiTheme::DrawGlassPanel(dl, origin, ImVec2(origin.x + size.x, origin.y + size.y),
                            r, mod.bgAlpha, mod.showBorder, g_theme.hudAccentBar, alphaMul, highlighted);
}

ImU32 GetItemTintColor(const std::string& id) {
    if (id.find("netherite") != std::string::npos) return IM_COL32(120, 108, 128, 255);
    if (id.find("diamond") != std::string::npos) return IM_COL32(72, 232, 224, 255);
    if (id.find("gold") != std::string::npos) return IM_COL32(248, 204, 72, 255);
    if (id.find("iron") != std::string::npos || id.find("shears") != std::string::npos ||
        id.find("bucket") != std::string::npos) return IM_COL32(224, 228, 236, 255);
    if (id.find("chainmail") != std::string::npos) return IM_COL32(162, 172, 186, 255);
    if (id.find("leather") != std::string::npos) return IM_COL32(188, 124, 78, 255);
    if (id.find("turtle") != std::string::npos || id.find("emerald") != std::string::npos)
        return IM_COL32(74, 214, 114, 255);
    if (id.find("elytra") != std::string::npos) return IM_COL32(158, 152, 196, 255);
    if (id.find("arrow") != std::string::npos) return IM_COL32(244, 238, 220, 255);
    if (id.find("bow") != std::string::npos || id.find("wood") != std::string::npos ||
        id.find("plank") != std::string::npos || id.find("stick") != std::string::npos ||
        id.find("log") != std::string::npos) return IM_COL32(196, 148, 96, 255);
    if (id.find("ender") != std::string::npos) return IM_COL32(52, 208, 180, 255);
    if (id.find("potion") != std::string::npos) return IM_COL32(190, 112, 255, 255);
    if (id.find("redstone") != std::string::npos || id.find("apple") != std::string::npos ||
        id.find("beef") != std::string::npos || id.find("pork") != std::string::npos ||
        id.find("tnt") != std::string::npos) return IM_COL32(236, 92, 92, 255);
    if (id.find("torch") != std::string::npos || id.find("lava") != std::string::npos ||
        id.find("blaze") != std::string::npos) return IM_COL32(255, 188, 76, 255);
    if (id.find("cobble") != std::string::npos || id.find("stone") != std::string::npos ||
        id.find("deepslate") != std::string::npos) return IM_COL32(154, 158, 168, 255);
    if (id.find("dirt") != std::string::npos || id.find("grass") != std::string::npos)
        return IM_COL32(138, 178, 96, 255);
    if (id.find("water") != std::string::npos || id.find("lapis") != std::string::npos)
        return IM_COL32(84, 154, 245, 255);
    return IM_COL32(204, 200, 222, 255);
}

std::string MakeShortItemLabel(const std::string& id) {
    if (id.empty()) return "";
    if (id == "arrow") return "ARW";
    if (id == "cobblestone") return "COB";
    if (id == "diamond") return "DIA";
    if (id == "golden_apple") return "GAP";
    if (id == "enchanted_golden_apple") return "EGA";
    if (id == "ender_pearl") return "PRL";
    if (id == "torch") return "TRC";
    if (id == "bow") return "BOW";
    if (id == "crossbow") return "XBW";
    if (id == "shield") return "SHD";
    if (id == "totem_of_undying") return "TOT";
    if (id == "water_bucket") return "WTR";
    if (id == "lava_bucket") return "LVA";
    if (id.find("_sword") != std::string::npos) return "SWD";
    if (id.find("_pickaxe") != std::string::npos) return "PCK";
    if (id.find("_axe") != std::string::npos) return "AXE";
    if (id.find("_shovel") != std::string::npos) return "SHV";
    if (id.find("_helmet") != std::string::npos) return "HLM";
    if (id.find("_chestplate") != std::string::npos) return "CHT";
    if (id.find("_leggings") != std::string::npos) return "LEG";
    if (id.find("_boots") != std::string::npos) return "BOT";

    // Take up to 3 uppercase letters from the last underscore token
    size_t pos = id.rfind('_');
    const char* s = (pos != std::string::npos && pos + 1 < id.size()) ? (id.c_str() + pos + 1) : id.c_str();
    std::string out;
    for (int i = 0; s[i] != '\0' && out.size() < 3; ++i) {
        char c = s[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.push_back(c);
    }
    return out;
}

void DrawArmorPieceIcon(ImDrawList* dl, int slotIdx, const ImVec2& c, float sz, ImU32 col) {
    float r = sz * 0.44f;
    switch (slotIdx) {
        case 0: { // Helmet
            dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y - r * 0.70f),
                              ImVec2(c.x + r * 0.85f, c.y + r * 0.10f), col, r * 0.40f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y - r * 0.10f),
                              ImVec2(c.x - r * 0.35f, c.y + r * 0.65f), col, 1.5f);
            dl->AddRectFilled(ImVec2(c.x + r * 0.35f, c.y - r * 0.10f),
                              ImVec2(c.x + r * 0.85f, c.y + r * 0.65f), col, 1.5f);
            break;
        }
        case 1: { // Chestplate
            dl->AddRectFilled(ImVec2(c.x - r * 0.95f, c.y - r * 0.72f),
                              ImVec2(c.x + r * 0.95f, c.y - r * 0.12f), col, 2.0f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.56f, c.y - r * 0.20f),
                              ImVec2(c.x + r * 0.56f, c.y + r * 0.80f), col, 2.0f);
            break;
        }
        case 2: { // Leggings
            dl->AddRectFilled(ImVec2(c.x - r * 0.66f, c.y - r * 0.78f),
                              ImVec2(c.x + r * 0.66f, c.y - r * 0.22f), col, 1.5f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.66f, c.y - r * 0.30f),
                              ImVec2(c.x - r * 0.12f, c.y + r * 0.82f), col, 1.5f);
            dl->AddRectFilled(ImVec2(c.x + r * 0.12f, c.y - r * 0.30f),
                              ImVec2(c.x + r * 0.66f, c.y + r * 0.82f), col, 1.5f);
            break;
        }
        default: { // Boots
            dl->AddRectFilled(ImVec2(c.x - r * 0.82f, c.y - r * 0.35f),
                              ImVec2(c.x - r * 0.14f, c.y + r * 0.68f), col, 2.0f);
            dl->AddRectFilled(ImVec2(c.x + r * 0.14f, c.y - r * 0.35f),
                              ImVec2(c.x + r * 0.82f, c.y + r * 0.68f), col, 2.0f);
            break;
        }
    }
}

void DrawDurabilityBar(ImDrawList* dl, const ImVec2& pMin, const ImVec2& pMax, float ratio, float alphaMul) {
    ratio = std::clamp(ratio, 0.0f, 1.0f);
    dl->AddRectFilled(pMin, pMax, UiTheme::ScaleAlpha(IM_COL32(16, 15, 22, 215), alphaMul), 2.0f);
    ImU32 fillCol = IM_COL32(72, 230, 128, 255);
    if (ratio < 0.25f) fillCol = IM_COL32(246, 78, 86, 255);
    else if (ratio < 0.55f) fillCol = IM_COL32(248, 198, 68, 255);
    float fillW = (pMax.x - pMin.x) * ratio;
    if (fillW > 1.0f) {
        dl->AddRectFilled(pMin, ImVec2(pMin.x + fillW, pMax.y), UiTheme::ScaleAlpha(fillCol, alphaMul), 2.0f);
    }
}

void RenderPillModule(const HudModule& mod, const FrameStats& stats, bool highlighted, float uiScale, float alphaMul) {
    ImFont* mainFont = UiTheme::GetHudFont(false);
    ImFont* smallFont = UiTheme::GetHudFont(true);
    float mainSz = mainFont->FontSize * 0.94f * uiScale;
    float labelSz = smallFont->FontSize * 0.92f * uiScale;
    bool shadow = g_theme.hudTextShadow;
    float shOff = 1.2f * uiScale;

    float padLeft = (g_theme.hudAccentBar ? 12.0f : 10.0f) * uiScale;
    float padRight = 10.0f * uiScale;
    float padY = 6.0f * uiScale;
    float gap = 6.5f * uiScale;

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto sa = [alphaMul](ImU32 c) { return UiTheme::ScaleAlpha(c, alphaMul); };
    ImU32 imgTint = IM_COL32(255, 255, 255, static_cast<int>(255.0f * alphaMul));

    switch (mod.id) {
        case ModuleId::Watermark: {
            const char* brand = "Horizon";
            ImVec2 bSz = MeasureText(mainFont, mainSz, brand);
            float w = padLeft + bSz.x + padRight;
            float h = bSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(origin.x + padLeft, cy - bSz.y * 0.5f),
                                    sa(IM_COL32(248, 248, 250, 255)), brand, shadow, shOff);
            break;
        }
        case ModuleId::FpsCounter: {
            char val[24]{};
            snprintf(val, sizeof(val), "%.0f FPS", stats.fps);

            ImVec2 vSz = MeasureText(mainFont, mainSz, val);
            float w = padLeft + vSz.x + padRight;
            float h = vSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(origin.x + padLeft, cy - vSz.y * 0.5f),
                                    sa(IM_COL32(248, 248, 250, 255)), val, shadow, shOff);
            break;
        }
        case ModuleId::CpsCounter: {
            char val[32]{};
            snprintf(val, sizeof(val), "%d | %d CPS", InputManager::GetLeftCps(), InputManager::GetRightCps());

            ImVec2 vSz = MeasureText(mainFont, mainSz, val);
            float w = padLeft + vSz.x + padRight;
            float h = vSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(origin.x + padLeft, cy - vSz.y * 0.5f),
                                    sa(IM_COL32(248, 248, 250, 255)), val, shadow, shOff);
            break;
        }
        case ModuleId::Clock: {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            char val[24]{};
            snprintf(val, sizeof(val), "%02u:%02u", st.wHour, st.wMinute);

            ImVec2 vSz = MeasureText(mainFont, mainSz, val);
            float w = padLeft + vSz.x + padRight;
            float h = vSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(origin.x + padLeft, cy - vSz.y * 0.5f),
                                    sa(IM_COL32(248, 248, 250, 255)), val, shadow, shOff);
            break;
        }
        case ModuleId::Coordinates: {
            auto gs = sdk::GameSdk::GetState();
            char buf[96]{};
            if (gs.hasPosition) {
                snprintf(buf, sizeof(buf), "%.0f, %.0f, %.0f", gs.posX, gs.posY, gs.posZ);
            } else {
                snprintf(buf, sizeof(buf), "---");
            }

            ImVec2 vSz = MeasureText(mainFont, mainSz, buf);
            float w = padLeft + vSz.x + padRight;
            float h = vSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            ImU32 valCol = sa(gs.hasPosition ? IM_COL32(248, 248, 250, 255) : IM_COL32(165, 165, 175, 220));
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(origin.x + padLeft, cy - vSz.y * 0.5f),
                                    valCol, buf, shadow, shOff);
            break;
        }
        case ModuleId::ScreenInfo: {
            auto gs = sdk::GameSdk::GetState();
            ImVec2 vSz = MeasureText(mainFont, mainSz * 0.90f, gs.screenName.c_str());
            float w = padLeft + vSz.x + padRight;
            float h = vSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            UiTheme::DrawShadowText(dl, mainFont, mainSz * 0.90f, ImVec2(origin.x + padLeft, cy - vSz.y * 0.5f),
                                    sa(IM_COL32(245, 245, 250, 255)), gs.screenName.c_str(), shadow, shOff);
            break;
        }
        case ModuleId::ToggleSprint: {
            bool active = mod.autoSprint || InputManager::IsSprintToggled();
            const char* text = mod.autoSprint
                ? "Sprinting (Auto)"
                : (InputManager::IsSprintToggled() ? "Sprinting (Toggled)" : "Sprint Off");
            ImVec2 tSz = MeasureText(mainFont, mainSz * 0.88f, text);
            float w = padLeft + tSz.x + padRight;
            float h = tSz.y + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cy = origin.y + h * 0.5f;
            ImU32 txtCol = sa(active ? IM_COL32(248, 248, 250, 255) : IM_COL32(165, 165, 175, 210));
            UiTheme::DrawShadowText(dl, mainFont, mainSz * 0.88f, ImVec2(origin.x + padLeft, cy - tSz.y * 0.5f),
                                    txtCol, text, shadow, shOff);
            break;
        }
        case ModuleId::Keystrokes: {
            float dt = ImGui::GetIO().DeltaTime;
            bool down[7] = {
                InputManager::IsKeyDown('W'),
                InputManager::IsKeyDown('A'),
                InputManager::IsKeyDown('S'),
                InputManager::IsKeyDown('D'),
                InputManager::IsKeyDown(VK_LBUTTON),
                InputManager::IsKeyDown(VK_RBUTTON),
                InputManager::IsKeyDown(VK_SPACE),
            };
            for (int i = 0; i < 7; ++i) {
                g_keyAnim[i] = UiTheme::ExpLerp(g_keyAnim[i], down[i] ? 1.0f : 0.0f, 20.0f, dt);
            }

            float key = 44.0f * uiScale;
            float gapPx = 4.0f * uiScale;
            float totalW = key * 3.0f + gapPx * 2.0f;
            float mouseH = 34.0f * uiScale;
            float spaceH = 22.0f * uiScale;
            float totalH = key * 2.0f + gapPx + gapPx + mouseH + (mod.showSpacebar ? (gapPx + spaceH) : 0.0f);

            ImGui::Dummy(ImVec2(totalW, totalH));
            float r = std::clamp(g_theme.rounding, 0.0f, 10.0f) * uiScale;

            if (highlighted) {
                dl->AddRect(ImVec2(origin.x - 4.0f, origin.y - 4.0f),
                            ImVec2(origin.x + totalW + 4.0f, origin.y + totalH + 4.0f),
                            UiTheme::ToU32(UiTheme::Accent(0.95f * alphaMul)), r + 3.0f, 0, 1.8f);
            }

            // Row 1: W
            DrawKeyBox(dl, ImVec2(origin.x + key + gapPx, origin.y), ImVec2(key, key),
                       "W", nullptr, false, g_keyAnim[0], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);
            // Row 2: A S D
            float y2 = origin.y + key + gapPx;
            DrawKeyBox(dl, ImVec2(origin.x, y2), ImVec2(key, key),
                       "A", nullptr, false, g_keyAnim[1], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);
            DrawKeyBox(dl, ImVec2(origin.x + key + gapPx, y2), ImVec2(key, key),
                       "S", nullptr, false, g_keyAnim[2], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);
            DrawKeyBox(dl, ImVec2(origin.x + (key + gapPx) * 2.0f, y2), ImVec2(key, key),
                       "D", nullptr, false, g_keyAnim[3], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);

            // Row 3: LMB / RMB
            float y3 = y2 + key + gapPx;
            float halfW = (totalW - gapPx) * 0.5f;
            char lBuf[16]{};
            char rBuf[16]{};
            if (mod.showCpsInKeystrokes) {
                snprintf(lBuf, sizeof(lBuf), "%d CPS", InputManager::GetLeftCps());
                snprintf(rBuf, sizeof(rBuf), "%d CPS", InputManager::GetRightCps());
            }
            DrawKeyBox(dl, ImVec2(origin.x, y3), ImVec2(halfW, mouseH),
                       "LMB", mod.showCpsInKeystrokes ? lBuf : nullptr, false,
                       g_keyAnim[4], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);
            DrawKeyBox(dl, ImVec2(origin.x + halfW + gapPx, y3), ImVec2(halfW, mouseH),
                       "RMB", mod.showCpsInKeystrokes ? rBuf : nullptr, false,
                       g_keyAnim[5], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);

            // Row 4: SPACE (sleek bar)
            if (mod.showSpacebar) {
                float y4 = y3 + mouseH + gapPx;
                DrawKeyBox(dl, ImVec2(origin.x, y4), ImVec2(totalW, spaceH),
                           "", nullptr, true, g_keyAnim[6], mod.bgAlpha, r, mod.showBorder, uiScale, alphaMul);
            }
            break;
        }
        case ModuleId::ArrowCounter: {
            auto inv = sdk::GameSdk::GetInventory();
            int arrows = inv.valid ? inv.totalArrows : 0;
            char val[16]{};
            snprintf(val, sizeof(val), "%d", arrows);

            float iconSz = 18.0f * uiScale;
            ImVec2 vSz = MeasureText(mainFont, mainSz, val);
            float w = padLeft + iconSz + gap * 0.7f + vSz.x + padRight;
            float h = std::max(vSz.y, iconSz) + padY * 2.0f;

            ImGui::Dummy(ImVec2(w, h));
            DrawPillHud(dl, origin, ImVec2(w, h), mod, highlighted, uiScale, alphaMul);

            float cx = origin.x + padLeft;
            float cy = origin.y + h * 0.5f;
            ImTextureID arrTex = ItemIcons::Get("arrow");
            if (arrTex) {
                ImU32 tint = sa(arrows > 0 ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 130));
                dl->AddImage(arrTex,
                             ImVec2(cx, cy - iconSz * 0.5f),
                             ImVec2(cx + iconSz, cy + iconSz * 0.5f),
                             ImVec2(0, 0), ImVec2(1, 1), tint);
            } else {
                ImU32 arrCol = sa(arrows > 0 ? IM_COL32(248, 244, 230, 255) : IM_COL32(142, 138, 160, 200));
                float hr = iconSz * 0.36f;
                ImVec2 pTail(cx + iconSz * 0.5f - hr, cy + hr);
                ImVec2 pTip(cx + iconSz * 0.5f + hr, cy - hr);
                dl->AddLine(pTail, pTip, arrCol, 1.8f * uiScale);
                dl->AddLine(pTip, ImVec2(pTip.x - hr * 0.85f, pTip.y), arrCol, 1.8f * uiScale);
                dl->AddLine(pTip, ImVec2(pTip.x, pTip.y + hr * 0.85f), arrCol, 1.8f * uiScale);
            }
            cx += iconSz + gap * 0.7f;

            ImU32 valCol = sa(arrows > 0 ? IM_COL32(248, 248, 250, 255) : IM_COL32(165, 165, 175, 215));
            UiTheme::DrawShadowText(dl, mainFont, mainSz, ImVec2(cx, cy - vSz.y * 0.5f),
                                    valCol, val, shadow, shOff);
            break;
        }
        case ModuleId::ArmorHud: {
            auto inv = sdk::GameSdk::GetInventory();
            bool hasAny = false;
            for (int i = 0; i < 4; ++i) {
                if (inv.valid && !inv.armor[i].empty) { hasAny = true; break; }
            }
            bool showSlots[4]{};
            int visibleCount = 0;
            for (int i = 0; i < 4; ++i) {
                showSlots[i] = (inv.valid && !inv.armor[i].empty) || mod.armorShowEmpty || (!hasAny && highlighted);
                if (showSlots[i]) ++visibleCount;
            }
            if (visibleCount == 0) {
                ImGui::Dummy(ImVec2(1.0f, 1.0f));
                break;
            }

            float iconSz = 26.0f * uiScale;
            float pad = 9.0f * uiScale;
            float rowGap = 6.0f * uiScale;
            float r = std::clamp(g_theme.rounding, 0.0f, 12.0f) * uiScale;

            auto drawArmorIcon = [&](int slotIdx, const sdk::ItemSlotInfo& slot, bool equipped, const ImVec2& center) {
                ImTextureID tex = equipped ? ItemIcons::Get(slot.rawId) : nullptr;
                if (tex) {
                    float hs = iconSz * 0.5f;
                    dl->AddImage(tex, ImVec2(center.x - hs, center.y - hs), ImVec2(center.x + hs, center.y + hs),
                                 ImVec2(0, 0), ImVec2(1, 1), imgTint);
                } else {
                    ImU32 col = sa(equipped ? GetItemTintColor(slot.rawId) : IM_COL32(120, 116, 138, 110));
                    DrawArmorPieceIcon(dl, slotIdx, center, iconSz * 0.85f, col);
                }
            };

            if (mod.armorHorizontal) {
                float cellW = 48.0f * uiScale;
                float cellH = 48.0f * uiScale;
                float w = pad * 2.0f + cellW * visibleCount + rowGap * (visibleCount - 1);
                float h = pad * 2.0f + cellH;
                ImGui::Dummy(ImVec2(w, h));
                UiTheme::DrawGlassPanel(dl, origin, ImVec2(origin.x + w, origin.y + h),
                                        r, mod.bgAlpha, mod.showBorder, false, alphaMul, highlighted);

                float x = origin.x + pad;
                for (int i = 0; i < 4; ++i) {
                    if (!showSlots[i]) continue;
                    const auto& slot = inv.armor[i];
                    bool equipped = inv.valid && !slot.empty;
                    drawArmorIcon(i, slot, equipped, ImVec2(x + cellW * 0.5f, origin.y + pad + 14.0f * uiScale));
                    if (equipped && slot.maxDamage > 0) {
                        int rem = std::max(0, slot.maxDamage - slot.damage);
                        float ratio = static_cast<float>(rem) / static_cast<float>(slot.maxDamage);
                        char dBuf[16]{};
                        if (mod.armorShowPercent) snprintf(dBuf, sizeof(dBuf), "%.0f%%", ratio * 100.0f);
                        else snprintf(dBuf, sizeof(dBuf), "%d", rem);
                        ImVec2 dSz = MeasureText(smallFont, labelSz * 0.90f, dBuf);
                        UiTheme::DrawShadowText(dl, smallFont, labelSz * 0.90f,
                                                ImVec2(x + (cellW - dSz.x) * 0.5f, origin.y + pad + 27.0f * uiScale),
                                                sa(IM_COL32(246, 245, 255, 245)), dBuf, shadow, shOff * 0.7f);
                        DrawDurabilityBar(dl,
                                          ImVec2(x + 4.0f * uiScale, origin.y + pad + cellH - 4.0f * uiScale),
                                          ImVec2(x + cellW - 4.0f * uiScale, origin.y + pad + cellH),
                                          ratio, alphaMul);
                    }
                    x += cellW + rowGap;
                }
            } else {
                float rowH = 28.0f * uiScale;
                float w = 112.0f * uiScale;
                float h = pad * 2.0f + rowH * visibleCount + rowGap * (visibleCount - 1);
                ImGui::Dummy(ImVec2(w, h));
                UiTheme::DrawGlassPanel(dl, origin, ImVec2(origin.x + w, origin.y + h),
                                        r, mod.bgAlpha, mod.showBorder, g_theme.hudAccentBar, alphaMul, highlighted);

                float y = origin.y + pad;
                float leftX = origin.x + (g_theme.hudAccentBar ? 14.0f : 10.0f) * uiScale;
                for (int i = 0; i < 4; ++i) {
                    if (!showSlots[i]) continue;
                    const auto& slot = inv.armor[i];
                    bool equipped = inv.valid && !slot.empty;
                    drawArmorIcon(i, slot, equipped, ImVec2(leftX + iconSz * 0.5f, y + rowH * 0.5f));

                    float textX = leftX + iconSz + 8.0f * uiScale;
                    if (equipped && slot.maxDamage > 0) {
                        int rem = std::max(0, slot.maxDamage - slot.damage);
                        float ratio = static_cast<float>(rem) / static_cast<float>(slot.maxDamage);
                        char dBuf[16]{};
                        if (mod.armorShowPercent) snprintf(dBuf, sizeof(dBuf), "%.0f%%", ratio * 100.0f);
                        else snprintf(dBuf, sizeof(dBuf), "%d", rem);
                        UiTheme::DrawShadowText(dl, smallFont, labelSz,
                                                ImVec2(textX, y + 1.0f * uiScale),
                                                sa(IM_COL32(250, 249, 255, 250)), dBuf, shadow, shOff * 0.7f);
                        DrawDurabilityBar(dl,
                                          ImVec2(textX, y + rowH - 6.0f * uiScale),
                                          ImVec2(origin.x + w - 10.0f * uiScale, y + rowH - 2.0f * uiScale),
                                          ratio, alphaMul);
                    } else if (!equipped) {
                        UiTheme::DrawShadowText(dl, smallFont, labelSz * 0.90f,
                                                ImVec2(textX, y + (rowH - labelSz * 0.90f) * 0.5f),
                                                sa(IM_COL32(130, 126, 148, 150)), "---", false, 0.0f);
                    }
                    y += rowH + rowGap;
                }
            }
            break;
        }
        case ModuleId::InventoryHud: {
            auto inv = sdk::GameSdk::GetInventory();
            float slotSz = 34.0f * uiScale;
            float slotGap = 3.5f * uiScale;
            float pad = 8.0f * uiScale;
            float w = pad * 2.0f + slotSz * 9.0f + slotGap * 8.0f;
            float h = pad * 2.0f + slotSz * 3.0f + slotGap * 2.0f;
            float r = std::clamp(g_theme.rounding, 0.0f, 12.0f) * uiScale;

            ImGui::Dummy(ImVec2(w, h));
            UiTheme::DrawGlassPanel(dl, origin, ImVec2(origin.x + w, origin.y + h),
                                    r, mod.bgAlpha, mod.showBorder, false, alphaMul, highlighted);

            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 9; ++col) {
                    int idx = 9 + row * 9 + col;
                    ImVec2 sMin(origin.x + pad + col * (slotSz + slotGap),
                                origin.y + pad + row * (slotSz + slotGap));
                    ImVec2 sMax(sMin.x + slotSz, sMin.y + slotSz);

                    dl->AddRectFilled(sMin, sMax, sa(IM_COL32(12, 11, 18, 145)), 4.0f * uiScale);
                    dl->AddRect(sMin, sMax, sa(IM_COL32(255, 255, 255, 22)), 4.0f * uiScale, 0, 1.0f);

                    if (inv.valid && !inv.items[idx].empty) {
                        const auto& item = inv.items[idx];
                        ImTextureID tex = ItemIcons::Get(item.rawId);
                        if (tex) {
                            float inset = 3.0f * uiScale;
                            dl->AddImage(tex,
                                         ImVec2(sMin.x + inset, sMin.y + inset),
                                         ImVec2(sMax.x - inset, sMax.y - inset),
                                         ImVec2(0, 0), ImVec2(1, 1), imgTint);
                        } else {
                            ImU32 tint = GetItemTintColor(item.rawId);
                            ImVec4 tv = ImGui::ColorConvertU32ToFloat4(tint);
                            tv.w = 0.24f * alphaMul;
                            dl->AddRectFilled(ImVec2(sMin.x + 1.0f, sMin.y + 1.0f),
                                              ImVec2(sMax.x - 1.0f, sMax.y - 1.0f),
                                              ImGui::ColorConvertFloat4ToU32(tv), 3.5f * uiScale);

                            std::string shortLbl = MakeShortItemLabel(item.rawId);
                            float lblSz = smallFont->FontSize * 0.74f * uiScale;
                            ImVec2 tSz = MeasureText(smallFont, lblSz, shortLbl.c_str());
                            UiTheme::DrawShadowText(dl, smallFont, lblSz,
                                                    ImVec2(sMin.x + (slotSz - tSz.x) * 0.5f,
                                                           sMin.y + (slotSz - tSz.y) * 0.5f - (item.count > 1 ? 2.5f * uiScale : 0.0f)),
                                                    sa(tint), shortLbl.c_str(), shadow, 1.0f * uiScale);
                        }

                        if (item.count > 1) {
                            char cBuf[8]{};
                            snprintf(cBuf, sizeof(cBuf), "%u", static_cast<unsigned>(item.count));
                            float cSzF = smallFont->FontSize * 0.76f * uiScale;
                            ImVec2 cSz = MeasureText(smallFont, cSzF, cBuf);
                            UiTheme::DrawShadowText(dl, smallFont, cSzF,
                                                    ImVec2(sMax.x - cSz.x - 2.0f * uiScale,
                                                           sMax.y - cSz.y - 1.0f * uiScale),
                                                    sa(IM_COL32(255, 255, 255, 255)), cBuf, true, 1.2f * uiScale);
                        }

                        if (item.maxDamage > 0 && item.damage > 0) {
                            float ratio = static_cast<float>(std::max(0, item.maxDamage - item.damage)) /
                                          static_cast<float>(item.maxDamage);
                            DrawDurabilityBar(dl,
                                              ImVec2(sMin.x + 3.0f * uiScale, sMax.y - 4.0f * uiScale),
                                              ImVec2(sMax.x - 3.0f * uiScale, sMax.y - 1.5f * uiScale),
                                              ratio, alphaMul);
                        }
                    }
                }
            }
            break;
        }
        case ModuleId::CpsLimiter:
        case ModuleId::Fullbright:
        case ModuleId::Zoom:
        case ModuleId::GuiScale:
        case ModuleId::TimeChanger:
        case ModuleId::BlockOutline:
        case ModuleId::Tablist:
            break;
    }
}

void RenderTablistOverlay(const FrameStats& stats) {
    HudModule* tab = ModuleManager::FindByKey("tablist");
    bool inGame = !InputManager::IsMenuOpen() &&
                  !InputManager::IsHudEditMode() &&
                  sdk::GameSdk::ShouldShowHud();
    bool tabHeld = tab && tab->enabled && inGame && ((GetAsyncKeyState(VK_TAB) & 0x8000) != 0);

    float dt = ImGui::GetIO().DeltaTime;
    g_tablistAnim = UiTheme::ExpLerp(g_tablistAnim, tabHeld ? 1.0f : 0.0f, tabHeld ? 22.0f : 26.0f, dt);
    if (g_tablistAnim < 0.01f) {
        g_tablistAnim = 0.0f;
        return;
    }

    float a = g_tablistAnim;
    float s = UiTheme::ComputeAutoScale(stats.height);
    auto players = sdk::GameSdk::GetPlayerList();

    ImFont* hudFont = UiTheme::GetHudFont(false);
    float rowSz = hudFont->FontSize * 0.88f * s;
    float rowH = 24.0f * s;
    float padX = 10.0f * s;
    float padY = 6.0f * s;

    // Auto-fit width cleanly to longest player name (no bloat, no client branding)
    float maxNameW = 140.0f * s;
    for (const auto& pl : players) {
        ImVec2 nSz = MeasureText(hudFont, rowSz, pl.name.c_str());
        maxNameW = std::max(maxNameW, nSz.x);
    }
    float panelW = std::clamp(maxNameW + padX * 2.0f + 16.0f * s, 180.0f * s, 320.0f * s);
    int rowCount = std::max(1, static_cast<int>(players.size()));
    float panelH = padY * 2.0f + rowH * static_cast<float>(rowCount);

    float y = 14.0f * s - (1.0f - a) * 8.0f * s;
    float x = (static_cast<float>(stats.width) - panelW) * 0.5f;
    ImVec2 pMin(x, y);
    ImVec2 pMax(x + panelW, y + panelH);
    float r = std::clamp(g_theme.rounding, 0.0f, 6.0f) * s;

    ImDrawList* fg = ImGui::GetForegroundDrawList();
    // Clean minimal Minecraft-style flat translucent dark box
    fg->AddRectFilled(pMin, pMax, IM_COL32(10, 10, 12, static_cast<int>(185.0f * a)), r);

    float ry = pMin.y + padY;
    if (players.empty()) {
        UiTheme::DrawShadowText(fg, hudFont, rowSz,
                                ImVec2(pMin.x + padX, ry + (rowH - rowSz) * 0.5f),
                                IM_COL32(180, 180, 185, static_cast<int>(220.0f * a)),
                                "...", g_theme.hudTextShadow, 1.2f * s);
    } else {
        for (const auto& pl : players) {
            ImVec2 rMin(pMin.x + 4.0f * s, ry + 1.0f * s);
            ImVec2 rMax(pMax.x - 4.0f * s, ry + rowH - 1.0f * s);
            fg->AddRectFilled(rMin, rMax, IM_COL32(255, 255, 255, static_cast<int>(14.0f * a)), 2.0f * s);
            UiTheme::DrawShadowText(fg, hudFont, rowSz,
                                    ImVec2(pMin.x + padX, ry + (rowH - rowSz) * 0.5f),
                                    IM_COL32(248, 248, 250, static_cast<int>(255.0f * a)),
                                    pl.name.c_str(), g_theme.hudTextShadow, 1.2f * s);
            ry += rowH;
        }
    }
}

} // namespace

void ModuleManager::Init() {
    if (!g_modules.empty()) return;
    ResetDefaults();
}

void ModuleManager::ResetDefaults() {
    g_theme = ClientTheme{};
    g_modules = {
        {ModuleId::Watermark, ModuleCategory::Hud, "watermark", "Watermark",
         "Sleek Horizon client badge & graphics backend", true, 18.0f, 18.0f, 1.0f, 0.64f, true, true},
        {ModuleId::Coordinates, ModuleCategory::Hud, "coordinates", "Coordinates",
         "Live player XYZ position and movement speed", true, 18.0f, 68.0f, 1.0f, 0.62f, true, true},
        {ModuleId::FpsCounter, ModuleCategory::Hud, "fps", "FPS Counter",
         "Real-time smoothed frame rate display", true, 1760.0f, 18.0f, 1.0f, 0.62f, true, true},
        {ModuleId::CpsCounter, ModuleCategory::PvP, "cps", "CPS Counter",
         "Left and right clicks per second tracker", true, 1745.0f, 68.0f, 1.0f, 0.62f, true, true},
        {ModuleId::Keystrokes, ModuleCategory::PvP, "keystrokes", "Keystrokes",
         "Animated WASD, LMB/RMB CPS, and Spacebar HUD", true, 1738.0f, 870.0f, 1.0f, 0.60f, true, true, true, true},
        {ModuleId::ToggleSprint, ModuleCategory::PvP, "toggle_sprint", "Toggle / Auto Sprint",
         "Native internal sprint signal (no key simulation)", false, 18.0f, 1020.0f, 1.0f, 0.62f, true, true},
        {ModuleId::Clock, ModuleCategory::Utility, "clock", "Clock",
         "Clean local system time overlay", false, 1755.0f, 118.0f, 1.0f, 0.62f, true, true},
        {ModuleId::CpsLimiter, ModuleCategory::PvP, "cps_limiter", "CPS Limiter",
         "Cap maximum LMB/RMB CPS sent to Minecraft", false, 18.0f, 160.0f, 1.0f, 0.62f, true, false},
        {ModuleId::Fullbright, ModuleCategory::Utility, "fullbright", "Fullbright",
         "Boost brightness to 10000% for clear vision in darkness", false, 18.0f, 200.0f, 1.0f, 0.62f, true, false},
        {ModuleId::Zoom, ModuleCategory::Utility, "zoom", "Zoom",
         "Hold C to smoothly zoom in by lowering FOV", true, 18.0f, 240.0f, 1.0f, 0.62f, true, false},
        {ModuleId::GuiScale, ModuleCategory::Utility, "gui_scale", "GUI Scale",
         "Change Minecraft's HUD & menu GUI scale beyond vanilla limits", false, 18.0f, 280.0f, 1.0f, 0.62f, true, false},
        {ModuleId::TimeChanger, ModuleCategory::Utility, "time_changer", "Time Changer",
         "Visually override world time of day (client-side only)", false, 18.0f, 320.0f, 1.0f, 0.62f, true, false},
        {ModuleId::BlockOutline, ModuleCategory::Utility, "block_outline", "Block Outline",
         "Customize selected block outline & translucent fill color", false, 18.0f, 360.0f, 1.0f, 0.62f, true, false},
        {ModuleId::Tablist, ModuleCategory::Hud, "tablist", "Tablist",
         "Hold TAB in-game to display a clean player list overlay", true, 18.0f, 400.0f, 1.0f, 0.62f, true, false},
        {ModuleId::ArmorHud, ModuleCategory::PvP, "armor_hud", "Armor HUD",
         "Displays equipped armor pieces and live durability", true, 18.0f, 360.0f, 1.0f, 0.62f, true, true},
        {ModuleId::InventoryHud, ModuleCategory::Hud, "inventory_hud", "Inventory HUD",
         "Live 9x3 grid preview of your main inventory", true, 18.0f, 540.0f, 1.0f, 0.60f, true, true},
        {ModuleId::ArrowCounter, ModuleCategory::PvP, "arrow_counter", "Arrow Counter",
         "Counts total arrows across your entire inventory", true, 1745.0f, 118.0f, 1.0f, 0.62f, true, true},
        {ModuleId::ScreenInfo, ModuleCategory::Utility, "screen_info", "Screen Info",
         "Current Minecraft UI screen name (diagnostic)", false, 18.0f, 968.0f, 1.0f, 0.62f, true, true},
    };
    g_needsLayoutFit = true;
}

void ModuleManager::ApplyDefaultLayout(uint32_t viewportWidth, uint32_t viewportHeight) {
    if (viewportWidth == 0 || viewportHeight == 0) return;

    float w = static_cast<float>(viewportWidth);
    float h = static_cast<float>(viewportHeight);
    float s = UiTheme::ComputeAutoScale(viewportHeight);
    float m = 18.0f * s;
    float pillH = 38.0f * s;
    float rowGap = 10.0f * s;

    // Keystrokes dimensions
    float ksKey = 48.0f * s;
    float ksGap = 5.0f * s;
    float ksW = ksKey * 3.0f + ksGap * 2.0f;
    float ksH = ksKey * 2.0f + ksGap * 3.0f + 38.0f * s + 26.0f * s;

    for (auto& mod : g_modules) {
        switch (mod.id) {
            case ModuleId::Watermark:
                mod.posX = m;
                mod.posY = m;
                break;
            case ModuleId::Coordinates:
                mod.posX = m;
                mod.posY = m + pillH + rowGap;
                break;
            case ModuleId::FpsCounter:
                mod.posX = std::max(m, w - m - 118.0f * s);
                mod.posY = m;
                break;
            case ModuleId::CpsCounter:
                mod.posX = std::max(m, w - m - 134.0f * s);
                mod.posY = m + pillH + rowGap;
                break;
            case ModuleId::Clock:
                mod.posX = std::max(m, w - m - 122.0f * s);
                mod.posY = m + (pillH + rowGap) * 2.0f;
                break;
            case ModuleId::Keystrokes:
                mod.posX = std::max(m, w - m - ksW);
                mod.posY = std::max(m, h - m - ksH);
                break;
            case ModuleId::ToggleSprint:
                mod.posX = m;
                mod.posY = std::max(m, h - m - pillH);
                break;
            case ModuleId::ScreenInfo:
                mod.posX = m;
                mod.posY = std::max(m, h - m - pillH * 2.0f - rowGap);
                break;
            case ModuleId::ArmorHud:
                mod.posX = m;
                mod.posY = std::max(m, h * 0.5f - 70.0f * s);
                break;
            case ModuleId::InventoryHud:
                mod.posX = m;
                mod.posY = std::max(m, h - m - 140.0f * s - pillH - rowGap);
                break;
            case ModuleId::ArrowCounter:
                mod.posX = std::max(m, w - m - 146.0f * s);
                mod.posY = m + (pillH + rowGap) * 2.0f;
                break;
            case ModuleId::CpsLimiter:
            case ModuleId::Fullbright:
            case ModuleId::Zoom:
            case ModuleId::GuiScale:
            case ModuleId::TimeChanger:
            case ModuleId::BlockOutline:
            case ModuleId::Tablist:
                break;
        }
    }
    g_needsLayoutFit = false;
    g_forceSyncWindowPos = true;
}

void ModuleManager::SetNeedsLayoutFit(bool needed) {
    g_needsLayoutFit = needed;
}

std::vector<HudModule>& ModuleManager::GetModules() {
    return g_modules;
}

HudModule* ModuleManager::FindByKey(const std::string& key) {
    for (auto& m : g_modules) {
        if (m.key == key) return &m;
    }
    return nullptr;
}

ClientTheme& ModuleManager::GetTheme() {
    return g_theme;
}

bool ModuleManager::IsSnapEnabled() {
    return g_snapEnabled;
}

void ModuleManager::SetSnapEnabled(bool enabled) {
    g_snapEnabled = enabled;
}

void ModuleManager::RenderHudModules(const FrameStats& stats, bool editMode) {
    if (g_needsLayoutFit && stats.width > 0 && stats.height > 0) {
        ApplyDefaultLayout(stats.width, stats.height);
    }

    RenderTablistOverlay(stats);

    float dt = ImGui::GetIO().DeltaTime;
    bool shouldShow = editMode || (g_theme.masterHudVisible && sdk::GameSdk::ShouldShowHud());

    float targetAlpha = shouldShow ? 1.0f : 0.0f;
    float fadeSpeed = (targetAlpha > g_hudAlpha) ? 18.0f : 24.0f;
    g_hudAlpha = UiTheme::ExpLerp(g_hudAlpha, targetAlpha, fadeSpeed, dt);
    if (g_hudAlpha < 0.01f) {
        g_hudAlpha = 0.0f;
        return;
    }

    float baseScale = UiTheme::ComputeAutoScale(stats.height);
    float vpW = static_cast<float>(stats.width);
    float vpH = static_cast<float>(stats.height);

    g_snapGuideX = false;
    g_snapGuideY = false;

    ImGuiCond posCond = (!editMode || g_forceSyncWindowPos) ? ImGuiCond_Always : ImGuiCond_Once;

    for (auto& mod : g_modules) {
        if (!mod.enabled) continue;
        if (!mod.hasHud) continue;
        if (mod.id == ModuleId::ToggleSprint && !mod.showSprintHud && !editMode) continue;

        float effScale = baseScale * std::clamp(mod.scale, 0.70f, 2.00f);

        // Keep positions inside viewport if window shrank
        if (vpW > 64.0f && vpH > 64.0f && !editMode) {
            mod.posX = std::clamp(mod.posX, 0.0f, vpW - 40.0f);
            mod.posY = std::clamp(mod.posY, 0.0f, vpH - 28.0f);
        }

        ImGui::SetNextWindowPos(ImVec2(mod.posX, mod.posY), posCond);

        ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav;

        if (!editMode) {
            flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

        std::string winId = "##HorizonMod_" + mod.key;
        if (ImGui::Begin(winId.c_str(), nullptr, flags)) {
            bool hovered = editMode && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            bool dragging = editMode && ImGui::IsMouseDragging(0) && ImGui::IsWindowFocused();
            bool highlighted = hovered || dragging;

            RenderPillModule(mod, stats, highlighted, effScale, g_hudAlpha);

            if (editMode) {
                ImVec2 cur = ImGui::GetWindowPos();
                ImVec2 sz = ImGui::GetWindowSize();

                // Magnetic snapping when dragging
                if (g_snapEnabled && dragging) {
                    const float snapDist = 10.0f;
                    const float margin = 18.0f * baseScale;
                    float cx = cur.x + sz.x * 0.5f;
                    float cy = cur.y + sz.y * 0.5f;

                    if (std::fabs(cx - vpW * 0.5f) < snapDist) {
                        cur.x = vpW * 0.5f - sz.x * 0.5f;
                        g_snapGuideX = true;
                        g_snapGuideXPos = vpW * 0.5f;
                    } else if (std::fabs(cur.x - margin) < snapDist) {
                        cur.x = margin;
                        g_snapGuideX = true;
                        g_snapGuideXPos = margin;
                    } else if (std::fabs((cur.x + sz.x) - (vpW - margin)) < snapDist) {
                        cur.x = vpW - margin - sz.x;
                        g_snapGuideX = true;
                        g_snapGuideXPos = vpW - margin;
                    }

                    if (std::fabs(cy - vpH * 0.5f) < snapDist) {
                        cur.y = vpH * 0.5f - sz.y * 0.5f;
                        g_snapGuideY = true;
                        g_snapGuideYPos = vpH * 0.5f;
                    } else if (std::fabs(cur.y - margin) < snapDist) {
                        cur.y = margin;
                        g_snapGuideY = true;
                        g_snapGuideYPos = margin;
                    } else if (std::fabs((cur.y + sz.y) - (vpH - margin)) < snapDist) {
                        cur.y = vpH - margin - sz.y;
                        g_snapGuideY = true;
                        g_snapGuideYPos = vpH - margin;
                    }
                    ImGui::SetWindowPos(cur);
                }

                cur.x = std::clamp(cur.x, 0.0f, std::max(0.0f, vpW - sz.x));
                cur.y = std::clamp(cur.y, 0.0f, std::max(0.0f, vpH - sz.y));
                mod.posX = cur.x;
                mod.posY = cur.y;

                // Floating module name badge above hovered/dragged widget
                if (highlighted) {
                    ImDrawList* fg = ImGui::GetForegroundDrawList();
                    ImFont* f = UiTheme::Fonts().small;
                    ImVec2 tSz = MeasureText(f, f->FontSize, mod.name.c_str());
                    float tagW = tSz.x + 14.0f;
                    float tagH = tSz.y + 6.0f;
                    float tagX = cur.x + (sz.x - tagW) * 0.5f;
                    float tagY = (cur.y > tagH + 6.0f) ? (cur.y - tagH - 4.0f) : (cur.y + sz.y + 4.0f);
                    fg->AddRectFilled(ImVec2(tagX, tagY), ImVec2(tagX + tagW, tagY + tagH),
                                      UiTheme::ToU32(UiTheme::Accent(0.92f)), 5.0f);
                    fg->AddText(f, f->FontSize, ImVec2(tagX + 7.0f, tagY + 3.0f),
                                IM_COL32(255, 255, 255, 255), mod.name.c_str());
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    g_forceSyncWindowPos = false;

    // Draw active magnetic snap guide lines
    if (editMode && (g_snapGuideX || g_snapGuideY)) {
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        ImU32 lineCol = UiTheme::ToU32(UiTheme::AccentBright(0.80f));
        if (g_snapGuideX) {
            fg->AddLine(ImVec2(g_snapGuideXPos, 0.0f), ImVec2(g_snapGuideXPos, vpH), lineCol, 1.5f);
        }
        if (g_snapGuideY) {
            fg->AddLine(ImVec2(0.0f, g_snapGuideYPos), ImVec2(vpW, g_snapGuideYPos), lineCol, 1.5f);
        }
    }
}

} // namespace horizon
