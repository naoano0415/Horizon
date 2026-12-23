#include "ui/click_gui.h"

#include "core/config.h"
#include "input/input_manager.h"
#include "modules/module_manager.h"
#include "sdk/game_sdk.h"
#include "ui/ui_theme.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace horizon {

namespace {

int g_activeTab = 0; // 0 = Modules, 1 = Appearance, 2 = SDK, 3 = Settings
int g_categoryFilter = 0; // 0 = All, 1 = HUD, 2 = PvP, 3 = Utility
char g_searchBuf[64]{};
std::string g_selectedModuleKey;

// Smooth UI animations
float g_openAnim = 0.0f;
float g_editAnim = 0.0f;
float g_tabFade = 1.0f;
float g_navIndicatorY = 0.0f;
bool g_navIndicatorInit = false;

// Toast notification
std::string g_toastText;
float g_toastTimer = 0.0f;
float g_toastAnim = 0.0f;

void ShowToastInternal(const char* msg) {
    g_toastText = msg ? msg : "";
    g_toastTimer = 2.6f;
}

void ShowToast(const char* msg) {
    ShowToastInternal(msg);
}

bool ContainsCaseInsensitive(const std::string& haystack, const char* needle) {
    if (!needle || needle[0] == '\0') return true;
    std::string h = haystack;
    std::string n = needle;
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

bool MatchesCategory(ModuleCategory cat, int filter) {
    if (filter == 0) return true;
    if (filter == 1) return cat == ModuleCategory::Hud;
    if (filter == 2) return cat == ModuleCategory::PvP;
    return cat == ModuleCategory::Utility;
}

void DrawSectionHeader(const char* title, const char* subtitle, float alpha) {
    const auto& f = UiTheme::Fonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();

    dl->AddText(f.bold, f.bold->FontSize * 1.15f, p,
                IM_COL32(250, 249, 255, static_cast<int>(255.0f * alpha)), title);
    float yOff = f.bold->FontSize * 1.15f + 3.0f;
    if (subtitle && subtitle[0] != '\0') {
        dl->AddText(f.small, f.small->FontSize, ImVec2(p.x, p.y + yOff),
                    IM_COL32(152, 148, 170, static_cast<int>(235.0f * alpha)), subtitle);
        yOff += f.small->FontSize + 10.0f;
    } else {
        yOff += 8.0f;
    }
    ImGui::Dummy(ImVec2(1.0f, yOff));
}

void RenderToast(const FrameStats& stats) {
    float dt = ImGui::GetIO().DeltaTime;
    if (g_toastTimer > 0.0f) {
        g_toastTimer = std::max(0.0f, g_toastTimer - dt);
    }
    g_toastAnim = UiTheme::ExpLerp(g_toastAnim, g_toastTimer > 0.0f ? 1.0f : 0.0f, 14.0f, dt);
    if (g_toastAnim < 0.01f || g_toastText.empty()) return;

    const auto& f = UiTheme::Fonts();
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    ImVec2 tSz = f.bold->CalcTextSizeA(f.bold->FontSize * 0.90f, FLT_MAX, 0.0f, g_toastText.c_str());
    float w = tSz.x + 44.0f;
    float h = 38.0f;
    float cx = static_cast<float>(stats.width) * 0.5f;
    float baseY = static_cast<float>(stats.height) - 58.0f;
    float y = baseY + (1.0f - g_toastAnim) * 20.0f;

    ImVec2 pMin(cx - w * 0.5f, y);
    ImVec2 pMax(cx + w * 0.5f, y + h);

    fg->AddRectFilled(pMin, pMax, IM_COL32(20, 20, 27, static_cast<int>(246.0f * g_toastAnim)), 8.0f);
    fg->AddRect(pMin, pMax, UiTheme::ToU32(UiTheme::Accent(0.80f * g_toastAnim)), 8.0f, 0, 1.2f);

    // Accent dot
    fg->AddCircleFilled(ImVec2(pMin.x + 18.0f, y + h * 0.5f), 4.5f,
                        UiTheme::ToU32(UiTheme::AccentBright(g_toastAnim)), 16);
    fg->AddText(f.bold, f.bold->FontSize * 0.90f,
                ImVec2(pMin.x + 31.0f, y + (h - tSz.y) * 0.5f),
                IM_COL32(250, 249, 255, static_cast<int>(255.0f * g_toastAnim)), g_toastText.c_str());
}

void RenderHudEditOverlay(const FrameStats& stats) {
    float dt = ImGui::GetIO().DeltaTime;
    g_editAnim = UiTheme::ExpLerp(g_editAnim, 1.0f, 14.0f, dt);

    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    ImVec2 vp(static_cast<float>(stats.width), static_cast<float>(stats.height));
    bg->AddRectFilled(ImVec2(0, 0), vp, IM_COL32(6, 5, 10, static_cast<int>(115.0f * g_editAnim)));

    // Subtle center axes
    ImU32 axisCol = IM_COL32(255, 255, 255, static_cast<int>(28.0f * g_editAnim));
    bg->AddLine(ImVec2(vp.x * 0.5f, 0.0f), ImVec2(vp.x * 0.5f, vp.y), axisCol, 1.0f);
    bg->AddLine(ImVec2(0.0f, vp.y * 0.5f), ImVec2(vp.x, vp.y * 0.5f), axisCol, 1.0f);

    // Floating flat top pill toolbar
    float slideY = 18.0f - (1.0f - g_editAnim) * 14.0f;
    ImGui::SetNextWindowPos(ImVec2(vp.x * 0.5f, slideY), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, g_editAnim);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 10.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.075f, 0.075f, 0.100f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, UiTheme::Accent(0.70f));

    if (ImGui::Begin("##HorizonHudEditBar", nullptr, flags)) {
        const auto& f = UiTheme::Fonts();
        ImGui::PushFont(f.bold);
        ImGui::TextColored(UiTheme::AccentBright(g_editAnim), "HUD EDITOR");
        ImGui::PopFont();
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("Drag widgets to move  |  ESC to exit");

        ImGui::SameLine(0.0f, 18.0f);
        bool snap = ModuleManager::IsSnapEnabled();
        if (UiTheme::PillButton(snap ? "Snap: ON" : "Snap: OFF", ImVec2(92.0f, 30.0f), false, g_editAnim)) {
            ModuleManager::SetSnapEnabled(!snap);
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (UiTheme::PillButton("Reset Layout", ImVec2(112.0f, 30.0f), false, g_editAnim)) {
            ModuleManager::ApplyDefaultLayout(stats.width, stats.height);
            ShowToast("Clean HUD layout applied");
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (UiTheme::PillButton("Done & Save", ImVec2(116.0f, 30.0f), true, g_editAnim)) {
            Config::Save();
            InputManager::SetHudEditMode(false);
            InputManager::SetMenuOpen(true);
            ShowToast("HUD layout saved");
        }
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void RenderModuleSettings(HudModule* mod, float alpha) {
    const auto& f = UiTheme::Fonts();

    // Header row: Back button + Icon + Module Name + Master Toggle
    if (UiTheme::PillButton("< Back", ImVec2(82.0f, 32.0f), false, alpha)) {
        g_selectedModuleKey.clear();
        g_tabFade = 0.0f;
        return;
    }

    ImGui::SameLine(0.0f, 14.0f);
    ImVec2 iconPos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(iconPos, ImVec2(iconPos.x + 32.0f, iconPos.y + 32.0f),
                      UiTheme::ToU32(UiTheme::Accent(0.18f * alpha)), 8.0f);
    UiTheme::DrawModuleIcon(dl, mod->id, ImVec2(iconPos.x + 16.0f, iconPos.y + 16.0f),
                            18.0f, UiTheme::ToU32(UiTheme::AccentBright(alpha)));
    ImGui::Dummy(ImVec2(32.0f, 32.0f));

    ImGui::SameLine(0.0f, 10.0f);
    ImVec2 titlePos = ImGui::GetCursorScreenPos();
    dl->AddText(f.bold, f.bold->FontSize * 1.10f, ImVec2(titlePos.x, titlePos.y + 5.0f),
                IM_COL32(250, 249, 255, static_cast<int>(255.0f * alpha)), mod->name.c_str());

    // Right-aligned master toggle
    float rightX = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x - 46.0f;
    ImGui::SetCursorScreenPos(ImVec2(rightX, iconPos.y + 4.0f));
    if (UiTheme::ToggleSwitch("##mod_master", &mod->enabled, alpha)) {
        Config::Save();
    }

    ImGui::Dummy(ImVec2(1.0f, 12.0f));

    if (mod->hasHud) {
        UiTheme::SliderFloat("Widget Scale", &mod->scale, 0.70f, 1.80f, "%.2fx", alpha);
        float bgPct = mod->bgAlpha * 100.0f;
        if (UiTheme::SliderFloat("Background Opacity", &bgPct, 0.0f, 95.0f, "%.0f%%", alpha)) {
            mod->bgAlpha = bgPct / 100.0f;
        }
        UiTheme::SettingToggleRow("Show Border", "Subtle glass rim around this HUD widget",
                                  &mod->showBorder, alpha);
    }

    if (mod->id == ModuleId::Keystrokes) {
        UiTheme::SettingToggleRow("Show CPS Inside LMB / RMB",
                                  "Displays live left and right CPS under mouse keys",
                                  &mod->showCpsInKeystrokes, alpha);
        UiTheme::SettingToggleRow("Show Spacebar", "Include sleek spacebar bar below LMB / RMB",
                                  &mod->showSpacebar, alpha);
    } else if (mod->id == ModuleId::CpsLimiter) {
        UiTheme::SettingToggleRow("Limit Left Click (LMB)", "Cap left mouse clicks per second",
                                  &mod->limitLeftCps, alpha);
        if (mod->limitLeftCps) {
            UiTheme::SliderInt("Max LMB CPS", &mod->maxLeftCps, 1, 25, " CPS", alpha);
        }
        UiTheme::SettingToggleRow("Limit Right Click (RMB)", "Cap right mouse clicks per second",
                                  &mod->limitRightCps, alpha);
        if (mod->limitRightCps) {
            UiTheme::SliderInt("Max RMB CPS", &mod->maxRightCps, 1, 25, " CPS", alpha);
        }
        UiTheme::SettingToggleRow("Only Limit In-Game", "Disable CPS cap inside menus & inventory",
                                  &mod->cpsLimitOnlyInGame, alpha);
    } else if (mod->id == ModuleId::ToggleSprint) {
        int mode = mod->autoSprint ? 1 : 0;
        const char* modes[] = {"Toggle Sprint", "Auto Sprint (Always On)"};
        if (UiTheme::SegmentedControl("##sprint_mode", &mode, modes, 2, alpha)) {
            mod->autoSprint = (mode == 1);
        }

        if (!mod->autoSprint) {
            static constexpr int kKeys[] = {VK_LCONTROL, 'R', 'F', VK_TAB, VK_CAPITAL, 'V'};
            static constexpr const char* kKeyNames[] = {"L-Ctrl", "R", "F", "Tab", "Caps", "V"};
            int curIdx = 0;
            for (int i = 0; i < 6; ++i) {
                if (mod->sprintToggleKey == kKeys[i]) {
                    curIdx = i;
                    break;
                }
            }
            ImGui::TextDisabled("Toggle Keybind");
            if (UiTheme::SegmentedControl("##sprint_key", &curIdx, kKeyNames, 6, alpha)) {
                mod->sprintToggleKey = kKeys[curIdx];
            }
        }
        UiTheme::SettingToggleRow("Show HUD Status Badge",
                                  "Display sprint status indicator in the HUD",
                                  &mod->showSprintHud, alpha);
    } else if (mod->id == ModuleId::Fullbright) {
        float pct = mod->fullbrightGamma * 100.0f;
        if (UiTheme::SliderFloat("Brightness Boost", &pct, 200.0f, 10000.0f, "%.0f%%", alpha)) {
            mod->fullbrightGamma = pct / 100.0f;
        }
        auto gs = sdk::GameSdk::GetState();
        if (gs.gammaOptionAddr) {
            ImGui::TextDisabled("Live gfx_gamma: %.0f%% (0x%llX)",
                                gs.currentGamma * 100.0f,
                                static_cast<unsigned long long>(gs.gammaOptionAddr));
        } else {
            ImGui::TextDisabled("Live gfx_gamma: Resolving... (or click Re-scan SDK)");
        }
    } else if (mod->id == ModuleId::Zoom) {
        static constexpr int kZoomKeys[] = {'C', 'V', 'Z', 'X', VK_LMENU, 'F'};
        static constexpr const char* kZoomKeyNames[] = {"C", "V", "Z", "X", "L-Alt", "F"};
        int curIdx = 0;
        for (int i = 0; i < 6; ++i) {
            if (mod->zoomKey == kZoomKeys[i]) {
                curIdx = i;
                break;
            }
        }
        ImGui::TextDisabled("Zoom Hold Key");
        if (UiTheme::SegmentedControl("##zoom_key", &curIdx, kZoomKeyNames, 6, alpha)) {
            mod->zoomKey = kZoomKeys[curIdx];
        }
        UiTheme::SliderFloat("Zoom FOV", &mod->zoomFov, 10.0f, 60.0f, "%.0f deg", alpha);
        UiTheme::SettingToggleRow("Smooth Zoom", "Smoothly animate FOV when zooming in and out",
                                  &mod->smoothZoom, alpha);
        auto gs = sdk::GameSdk::GetState();
        if (gs.fovOptionAddr) {
            ImGui::TextDisabled("Live gfx_field_of_view: %.1f deg (0x%llX)",
                                gs.currentFov,
                                static_cast<unsigned long long>(gs.fovOptionAddr));
        } else {
            ImGui::TextDisabled("Live gfx_field_of_view: Resolving... (or click Re-scan SDK)");
        }
    } else if (mod->id == ModuleId::ArmorHud) {
        int layout = mod->armorHorizontal ? 1 : 0;
        const char* layouts[] = {"Vertical Stack", "Horizontal Row"};
        if (UiTheme::SegmentedControl("##armor_layout", &layout, layouts, 2, alpha)) {
            mod->armorHorizontal = (layout == 1);
        }
        UiTheme::SettingToggleRow("Show Durability Percentage", "Show remaining durability as % instead of raw points",
                                  &mod->armorShowPercent, alpha);
        UiTheme::SettingToggleRow("Show Empty Slots", "Display placeholder icons for unequipped armor slots",
                                  &mod->armorShowEmpty, alpha);
    } else if (mod->id == ModuleId::GuiScale) {
        UiTheme::SliderFloat("GUI Scale", &mod->guiScaleValue, 0.50f, 4.00f, "%.2fx", alpha);
        ImGui::TextDisabled("Quick Presets (decimal scale directly applied to GuiData)");
        static const float kScalePresets[] = {0.75f, 1.00f, 1.25f, 1.50f, 2.00f, 2.50f, 3.00f};
        static const char* kScaleLabels[] = {"0.75x", "1.0x", "1.25x", "1.5x", "2.0x", "2.5x", "3.0x"};
        int curIdx = -1;
        for (int i = 0; i < 7; ++i) {
            if (std::fabs(mod->guiScaleValue - kScalePresets[i]) < 0.02f) {
                curIdx = i;
                break;
            }
        }
        int selIdx = (curIdx >= 0) ? curIdx : 0;
        if (UiTheme::SegmentedControl("##gui_scale_presets", &selIdx, kScaleLabels, 7, alpha)) {
            mod->guiScaleValue = kScalePresets[selIdx];
        }
        auto gs = sdk::GameSdk::GetState();
        if (gs.guiDataAddr) {
            ImGui::TextDisabled("Live GuiData scale: %.2fx (0x%llX)",
                                gs.currentGuiScale,
                                static_cast<unsigned long long>(gs.guiDataAddr));
        } else {
            ImGui::TextDisabled("Live GuiData: Resolving... (or click Re-scan SDK)");
        }
    } else if (mod->id == ModuleId::TimeChanger) {
        UiTheme::SliderFloat("World Time (Ticks)", &mod->timeValue, 0.0f, 24000.0f, "%.0f", alpha);
        ImGui::TextDisabled("Time Presets (Visual only, does not affect server time)");
        static const float kTimePresets[] = {0.0f, 6000.0f, 12000.0f, 18000.0f};
        static const char* kTimeLabels[] = {"Sunrise", "Noon", "Sunset", "Midnight"};
        int curIdx = -1;
        for (int i = 0; i < 4; ++i) {
            if (std::fabs(mod->timeValue - kTimePresets[i]) < 250.0f) {
                curIdx = i;
                break;
            }
        }
        int seg = curIdx >= 0 ? curIdx : 0;
        if (UiTheme::SegmentedControl("##time_presets", &seg, kTimeLabels, 4, alpha)) {
            mod->timeValue = kTimePresets[seg];
        }
    } else if (mod->id == ModuleId::BlockOutline) {
        UiTheme::SettingToggleRow("Rainbow / Chroma", "Smoothly cycle outline & fill colors through RGB spectrum",
                                  &mod->outlineRainbow, alpha);
        if (!mod->outlineRainbow) {
            ImGui::ColorEdit4("Outline Line Color", mod->outlineColor);
        } else {
            UiTheme::SliderFloat("Outline Line Opacity", &mod->outlineColor[3], 0.10f, 1.00f, "%.2f", alpha);
        }
        UiTheme::SettingToggleRow("Block Fill Overlay", "Render translucent colored fill over the selected block",
                                  &mod->outlineFill, alpha);
        if (mod->outlineFill) {
            if (!mod->outlineRainbow) {
                ImGui::ColorEdit4("Fill Overlay Color", mod->outlineFillColor);
            } else {
                UiTheme::SliderFloat("Fill Overlay Opacity", &mod->outlineFillColor[3], 0.05f, 0.85f, "%.2f", alpha);
            }
        }
    } else if (mod->id == ModuleId::Tablist) {
        UiTheme::SettingToggleRow("Show Info Footer", "Display FPS, coordinates, and backend in the Tablist footer",
                                  &mod->tablistShowFooter, alpha);
        ImGui::TextDisabled("Hold TAB while in-game to view the player list.");
    }

    ImGui::Dummy(ImVec2(1.0f, 6.0f));
    if (UiTheme::PillButton("Save Settings", ImVec2(140.0f, 36.0f), true, alpha)) {
        Config::Save();
        ShowToast("Module settings saved");
    }
}

void RenderModulesTab(float alpha) {
    auto& modules = ModuleManager::GetModules();

    if (!g_selectedModuleKey.empty()) {
        if (HudModule* mod = ModuleManager::FindByKey(g_selectedModuleKey)) {
            RenderModuleSettings(mod, alpha);
            return;
        }
        g_selectedModuleKey.clear();
    }

    // Warn clearly if Master HUD (F8) is turned OFF so user isn't confused why HUD isn't showing
    auto& theme = ModuleManager::GetTheme();
    float availW = ImGui::GetContentRegionAvail().x;
    if (!theme.masterHudVisible) {
        ImVec2 bp = ImGui::GetCursorScreenPos();
        float bannerH = 44.0f;
        ImVec2 bpMax(bp.x + availW, bp.y + bannerH);
        ImDrawList* bdl = ImGui::GetWindowDrawList();
        bdl->AddRectFilled(bp, bpMax, IM_COL32(58, 28, 34, static_cast<int>(230.0f * alpha)), 10.0f);
        bdl->AddRect(bp, bpMax, UiTheme::ToU32(UiTheme::Accent(0.85f * alpha)), 10.0f, 0, 1.4f);

        const auto& bf = UiTheme::Fonts();
        bdl->AddText(bf.bold, bf.bold->FontSize * 0.90f,
                     ImVec2(bp.x + 14.0f, bp.y + (bannerH - bf.bold->FontSize * 0.90f) * 0.5f),
                     IM_COL32(255, 232, 236, static_cast<int>(255.0f * alpha)),
                     "Master HUD is OFF (F8) - HUD overlays are hidden");

        float btnW = 112.0f;
        float btnH = 28.0f;
        ImGui::SetCursorScreenPos(ImVec2(bpMax.x - btnW - 10.0f, bp.y + (bannerH - btnH) * 0.5f));
        if (UiTheme::PillButton("Enable HUD", ImVec2(btnW, btnH), true, alpha)) {
            theme.masterHudVisible = true;
            Config::Save();
            ShowToast("Master HUD enabled");
        }
        ImGui::SetCursorScreenPos(ImVec2(bp.x, bpMax.y + 10.0f));
        ImGui::Dummy(ImVec2(availW, 0.0f));
    }

    // Search + Category Filter Row
    float searchW = std::clamp(availW * 0.42f, 180.0f, 260.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.105f, 0.098f, 0.138f, 0.95f * alpha));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.10f * alpha));
    ImGui::SetNextItemWidth(searchW);
    ImGui::InputTextWithHint("##ModSearch", "Search modules...", g_searchBuf, sizeof(g_searchBuf));
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    ImGui::SameLine(0.0f, 12.0f);
    const char* cats[] = {"All", "HUD", "PvP", "Utility"};
    ImGui::BeginGroup();
    float catW = availW - searchW - 12.0f;
    if (catW > 140.0f) {
        ImGui::PushItemWidth(catW);
        UiTheme::SegmentedControl("##CatFilter", &g_categoryFilter, cats, 4, alpha);
        ImGui::PopItemWidth();
    }
    ImGui::EndGroup();

    ImGui::Dummy(ImVec2(1.0f, 4.0f));

    // Compact 3-column minimal flat module cards (no AI filler descriptions or redundant tags)
    int cols = (availW >= 520.0f) ? 3 : 2;
    float gap = 10.0f;
    float cardW = (availW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float cardH = 88.0f;
    const auto& f = UiTheme::Fonts();

    int visibleIdx = 0;
    for (auto& mod : modules) {
        if (!MatchesCategory(mod.category, g_categoryFilter)) continue;
        if (!ContainsCaseInsensitive(mod.name, g_searchBuf)) {
            continue;
        }

        if (visibleIdx % cols != 0) {
            ImGui::SameLine(0.0f, gap);
        }

        ImGui::PushID(mod.key.c_str());
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 pMax(p.x + cardW, p.y + cardH);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        bool hovered = ImGui::IsMouseHoveringRect(p, pMax) && ImGui::IsWindowHovered();
        float hov = UiTheme::AnimFloat(ImGui::GetID("##card_hov"), hovered ? 1.0f : 0.0f, 16.0f);
        float en = UiTheme::AnimFloat(ImGui::GetID("##card_en"), mod.enabled ? 1.0f : 0.0f, 16.0f);

        // Clean neutral dark flat card
        ImU32 cardBg = IM_COL32(
            static_cast<int>(24.0f + 7.0f * hov),
            static_cast<int>(24.0f + 7.0f * hov),
            static_cast<int>(28.0f + 8.0f * hov),
            static_cast<int>(250.0f * alpha));
        dl->AddRectFilled(p, pMax, cardBg, 7.0f);

        ImU32 borderCol = (en > 0.05f)
            ? UiTheme::ToU32(UiTheme::Accent((0.35f + 0.45f * en) * alpha))
            : IM_COL32(255, 255, 255, static_cast<int>((14.0f + 16.0f * hov) * alpha));
        dl->AddRect(p, pMax, borderCol, 7.0f, 0, (en > 0.5f) ? 1.3f : 1.0f);

        // Icon + Module Name (top row)
        ImVec2 badgeMin(p.x + 12.0f, p.y + 12.0f);
        ImVec2 badgeMax(badgeMin.x + 28.0f, badgeMin.y + 28.0f);
        ImU32 badgeBg = en > 0.05f
            ? UiTheme::ToU32(UiTheme::Accent(0.18f * alpha))
            : IM_COL32(34, 34, 40, static_cast<int>(240.0f * alpha));
        dl->AddRectFilled(badgeMin, badgeMax, badgeBg, 6.0f);

        ImU32 iconCol = en > 0.05f
            ? UiTheme::ToU32(UiTheme::AccentBright(alpha))
            : IM_COL32(170, 170, 180, static_cast<int>(235.0f * alpha));
        UiTheme::DrawModuleIcon(dl, mod.id, ImVec2(badgeMin.x + 14.0f, badgeMin.y + 14.0f), 16.0f, iconCol);

        dl->AddText(f.bold, f.bold->FontSize * 0.90f,
                    ImVec2(badgeMax.x + 10.0f, p.y + 17.0f),
                    IM_COL32(246, 246, 250, static_cast<int>(255.0f * alpha)), mod.name.c_str());

        // Bottom controls: Toggle left, Settings right
        ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, pMax.y - 32.0f));
        if (UiTheme::ToggleSwitch("##en", &mod.enabled, alpha)) {
            Config::Save();
        }

        ImGui::SetCursorScreenPos(ImVec2(pMax.x - 76.0f, pMax.y - 34.0f));
        if (UiTheme::PillButton("Settings", ImVec2(64.0f, 24.0f), false, alpha)) {
            g_selectedModuleKey = mod.key;
            g_tabFade = 0.0f;
        }

        // Advance cursor to reserve full card footprint
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(cardW, cardH));
        ImGui::PopID();

        if ((visibleIdx + 1) % cols == 0) {
            ImGui::Dummy(ImVec2(1.0f, gap - 6.0f));
        }
        ++visibleIdx;
    }

    if (visibleIdx == 0) {
        ImGui::Dummy(ImVec2(1.0f, 24.0f));
        ImGui::TextDisabled("No modules match your search.");
    }
}

void RenderAppearanceTab(const FrameStats& stats, float alpha) {
    auto& theme = ModuleManager::GetTheme();
    const auto& f = UiTheme::Fonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    DrawSectionHeader("Appearance & Theme", "Customize Horizon's Flarial-inspired look, colors, and HUD typography", alpha);

    // Live HUD Preview strip
    {
        float availW = ImGui::GetContentRegionAvail().x;
        ImVec2 p = ImGui::GetCursorScreenPos();
        float h = 68.0f;
        ImVec2 pMax(p.x + availW, p.y + h);

        // Subtle Minecraft-horizon sky-to-twilight backdrop inside preview
        dl->AddRectFilledMultiColor(
            p, pMax,
            IM_COL32(28, 36, 58, static_cast<int>(210.0f * alpha)),
            IM_COL32(42, 30, 56, static_cast<int>(210.0f * alpha)),
            IM_COL32(20, 26, 36, static_cast<int>(230.0f * alpha)),
            IM_COL32(18, 22, 32, static_cast<int>(230.0f * alpha)));
        dl->AddRect(p, pMax, IM_COL32(255, 255, 255, static_cast<int>(24.0f * alpha)), 11.0f);

        // Mini preview pills
        ImFont* hudF = UiTheme::GetHudFont(false);
        ImFont* hudS = UiTheme::GetHudFont(true);
        float r = std::clamp(theme.rounding, 0.0f, 12.0f);

        ImVec2 pill1Min(p.x + 16.0f, p.y + 16.0f);
        ImVec2 pill1Max(pill1Min.x + 114.0f, pill1Min.y + 36.0f);
        UiTheme::DrawGlassPanel(dl, pill1Min, pill1Max, r, 0.65f, true, theme.hudAccentBar, alpha, false);
        UiTheme::DrawShadowText(dl, hudF, hudF->FontSize * 0.92f,
                                ImVec2(pill1Min.x + (theme.hudAccentBar ? 14.0f : 11.0f), pill1Min.y + 8.0f),
                                IM_COL32(252, 251, 255, static_cast<int>(255.0f * alpha)), "144",
                                theme.hudTextShadow, 1.3f);
        UiTheme::DrawShadowText(dl, hudS, hudS->FontSize * 0.92f,
                                ImVec2(pill1Min.x + (theme.hudAccentBar ? 56.0f : 53.0f), pill1Min.y + 11.0f),
                                UiTheme::ToU32(UiTheme::AccentBright(alpha)), "FPS",
                                theme.hudTextShadow, 1.1f);

        ImVec2 pill2Min(pill1Max.x + 12.0f, p.y + 16.0f);
        ImVec2 pill2Max(pill2Min.x + 162.0f, pill2Min.y + 36.0f);
        UiTheme::DrawGlassPanel(dl, pill2Min, pill2Max, r, 0.65f, true, theme.hudAccentBar, alpha, false);
        UiTheme::DrawShadowText(dl, hudS, hudS->FontSize * 0.92f,
                                ImVec2(pill2Min.x + (theme.hudAccentBar ? 14.0f : 11.0f), pill2Min.y + 11.0f),
                                UiTheme::ToU32(UiTheme::AccentBright(alpha)), "XYZ",
                                theme.hudTextShadow, 1.1f);
        UiTheme::DrawShadowText(dl, hudF, hudF->FontSize * 0.90f,
                                ImVec2(pill2Min.x + (theme.hudAccentBar ? 48.0f : 45.0f), pill2Min.y + 8.0f),
                                IM_COL32(252, 251, 255, static_cast<int>(255.0f * alpha)), "128  64  -42",
                                theme.hudTextShadow, 1.3f);

        dl->AddText(f.small, f.small->FontSize, ImVec2(pMax.x - 98.0f, p.y + 26.0f),
                    IM_COL32(220, 218, 235, static_cast<int>(180.0f * alpha)), "LIVE PREVIEW");

        ImGui::Dummy(ImVec2(availW, h + 10.0f));
    }

    // Theme Presets Row
    ImGui::TextDisabled("Accent Presets");
    int presetCount = 0;
    const ThemePreset* presets = UiTheme::GetPresets(presetCount);
    float availW = ImGui::GetContentRegionAvail().x;
    float pGap = 8.0f;
    float chipW = (availW - pGap * static_cast<float>(presetCount - 1)) / static_cast<float>(presetCount);

    for (int i = 0; i < presetCount; ++i) {
        if (i > 0) ImGui::SameLine(0.0f, pGap);
        ImGui::PushID(i);
        ImVec2 cp = ImGui::GetCursorScreenPos();
        bool clicked = ImGui::InvisibleButton("##preset", ImVec2(chipW, 44.0f));
        bool hov = ImGui::IsItemHovered();
        if (clicked) {
            theme.accentColor[0] = presets[i].r;
            theme.accentColor[1] = presets[i].g;
            theme.accentColor[2] = presets[i].b;
            Config::Save();
            ShowToast(presets[i].name);
        }

        bool selected =
            std::fabs(theme.accentColor[0] - presets[i].r) < 0.03f &&
            std::fabs(theme.accentColor[1] - presets[i].g) < 0.03f &&
            std::fabs(theme.accentColor[2] - presets[i].b) < 0.03f;

        ImVec2 cpMax(cp.x + chipW, cp.y + 44.0f);
        dl->AddRectFilled(cp, cpMax,
                          IM_COL32(30, 27, 40, static_cast<int>((hov ? 245.0f : 205.0f) * alpha)), 9.0f);
        dl->AddRect(cp, cpMax,
                    selected
                        ? UiTheme::ToU32(ImVec4(presets[i].r, presets[i].g, presets[i].b, alpha))
                        : IM_COL32(255, 255, 255, static_cast<int>(20.0f * alpha)),
                    9.0f, 0, selected ? 1.8f : 1.0f);

        // Swatch dot
        dl->AddCircleFilled(ImVec2(cp.x + chipW * 0.5f, cp.y + 16.0f), 7.0f,
                            UiTheme::ToU32(ImVec4(presets[i].r, presets[i].g, presets[i].b, alpha)), 18);

        ImVec2 nSz = f.small->CalcTextSizeA(f.small->FontSize * 0.84f, FLT_MAX, 0.0f, presets[i].name);
        dl->AddText(f.small, f.small->FontSize * 0.84f,
                    ImVec2(cp.x + (chipW - nSz.x) * 0.5f, cp.y + 27.0f),
                    IM_COL32(230, 228, 240, static_cast<int>(235.0f * alpha)), presets[i].name);
        ImGui::PopID();
    }

    ImGui::Dummy(ImVec2(1.0f, 6.0f));
    ImGui::ColorEdit3("Custom Accent Color", theme.accentColor);
    ImGui::Dummy(ImVec2(1.0f, 6.0f));

    // HUD Font Style Selector
    ImGui::TextDisabled("HUD Typography");
    const char* fontLabels[2] = {
        "Modern Clean (Segoe)",
        UiTheme::Fonts().hasMinecraftFont ? "Minecraft (Mojangles)" : "Minecraft (Unavailable)"
    };
    if (UiTheme::SegmentedControl("##hud_font", &theme.hudFontStyle, fontLabels, 2, alpha)) {
        if (theme.hudFontStyle == 1 && !UiTheme::Fonts().hasMinecraftFont) {
            theme.hudFontStyle = 0;
            ShowToast("Mojangles.ttf not found");
        } else {
            Config::Save();
        }
    }

    UiTheme::SliderFloat("Corner Rounding", &theme.rounding, 0.0f, 14.0f, "%.0f px", alpha);
    UiTheme::SliderFloat("Global UI Scale", &theme.uiScale, 0.80f, 1.35f, "%.2fx", alpha);

    UiTheme::SettingToggleRow("Minecraft Text Shadow", "Crisp drop shadow for high readability over sky & snow",
                              &theme.hudTextShadow, alpha);
    UiTheme::SettingToggleRow("Accent Pill Stripe", "Sleek colored accent bar on the left edge of HUD pills",
                              &theme.hudAccentBar, alpha);
    UiTheme::SettingToggleRow("Master HUD Visible (F8)", "Toggle all in-game HUD overlays at once",
                              &theme.masterHudVisible, alpha);

    ImGui::Dummy(ImVec2(1.0f, 4.0f));
    if (UiTheme::PillButton("Save Appearance", ImVec2(150.0f, 36.0f), true, alpha)) {
        Config::Save();
        ShowToast("Appearance saved");
    }
    ImGui::SameLine(0.0f, 10.0f);
    if (UiTheme::PillButton("Reset Clean Layout", ImVec2(160.0f, 36.0f), false, alpha)) {
        ModuleManager::ApplyDefaultLayout(stats.width, stats.height);
        Config::Save();
        ShowToast("HUD layout reset");
    }
}

void RenderSdkTab(float alpha) {
    auto gs = sdk::GameSdk::GetState();
    const auto& f = UiTheme::Fonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    DrawSectionHeader("Minecraft Education 26.32 SDK", "Live memory hooks, screen state, and player telemetry", alpha);

    // Status banner card
    float availW = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 pMax(p.x + availW, p.y + 52.0f);
    dl->AddRectFilled(p, pMax, IM_COL32(28, 26, 38, static_cast<int>(215.0f * alpha)), 10.0f);
    dl->AddRect(p, pMax, IM_COL32(255, 255, 255, static_cast<int>(20.0f * alpha)), 10.0f);

    bool ok = gs.inWorld || gs.getPosHookAddr != 0 || gs.hudCheckHookAddr != 0;
    ImU32 dotCol = ok
        ? IM_COL32(46, 213, 115, static_cast<int>(255.0f * alpha))
        : IM_COL32(255, 165, 2, static_cast<int>(255.0f * alpha));
    dl->AddCircleFilled(ImVec2(p.x + 20.0f, p.y + 26.0f), 5.5f, dotCol, 16);
    dl->AddText(f.bold, f.bold->FontSize * 0.94f, ImVec2(p.x + 36.0f, p.y + 16.0f),
                IM_COL32(250, 249, 255, static_cast<int>(255.0f * alpha)), gs.statusMessage.c_str());
    ImGui::Dummy(ImVec2(availW, 62.0f));

    // Telemetry card
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.095f, 0.135f, 0.85f * alpha));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    if (ImGui::BeginChild("##SdkDetails", ImVec2(availW, 270.0f), true)) {
        ImGui::Text("Screen Name    : %s", gs.screenName.c_str());
        ImGui::Text("In World       : %s", gs.inWorld ? "Yes" : "No");
        if (gs.hasPosition) {
            ImGui::Text("Player XYZ     : %.2f, %.2f, %.2f (%.2f b/s)", gs.posX, gs.posY, gs.posZ, gs.speedBps);
        } else {
            ImGui::TextDisabled("Player XYZ     : (join a world to resolve)");
        }
        ImGui::Separator();
        ImGui::TextDisabled("Hook Diagnostics");
        ImGui::Text("Module Base    : 0x%llX (size 0x%zX)", static_cast<unsigned long long>(gs.moduleBase), gs.moduleSize);
        ImGui::Text("Position Hook  : 0x%llX (calls: %u)", static_cast<unsigned long long>(gs.getPosHookAddr), gs.getPosCalls);
        ImGui::Text("Screen Hook    : 0x%llX (calls: %u)", static_cast<unsigned long long>(gs.hudCheckHookAddr), gs.hudCheckCalls);
        ImGui::Text("Sprint Hook    : 0x%llX (calls: %u)", static_cast<unsigned long long>(gs.sprintHookAddr), gs.sprintHookCalls);
        ImGui::Text("Gamma Option   : 0x%llX (%.0f%%)", static_cast<unsigned long long>(gs.gammaOptionAddr), gs.currentGamma * 100.0f);
        ImGui::Text("FOV Option     : 0x%llX (%.1f deg)", static_cast<unsigned long long>(gs.fovOptionAddr), gs.currentFov);
        ImGui::Text("GUI Scale Data : 0x%llX (%.2fx)", static_cast<unsigned long long>(gs.guiDataAddr), gs.currentGuiScale);
        ImGui::Text("Inv/Armor Hook : 0x%llX / 0x%llX (calls: %u)",
                    static_cast<unsigned long long>(gs.invHookAddr),
                    static_cast<unsigned long long>(gs.armorHookAddr),
                    gs.invHookCalls);
        ImGui::Text("LocalPlayer    : 0x%llX", static_cast<unsigned long long>(gs.lastPlayerAddr));
        ImGui::Text("Pos Object     : 0x%llX", static_cast<unsigned long long>(gs.lastPosObj));
        ImGui::Text("Screen Context : 0x%llX", static_cast<unsigned long long>(gs.lastScreenCtx));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(1.0f, 8.0f));
    if (UiTheme::PillButton("Re-scan SDK", ImVec2(140.0f, 36.0f), true, alpha)) {
        sdk::GameSdk::RescanAsync();
        ShowToast("Re-scanning Minecraft.Windows.exe...");
    }
}

void RenderSettingsTab(const FrameStats& stats, float alpha) {
    DrawSectionHeader("Client Settings & Shortcuts", "Horizon v0.5 Flarial-Inspired UI  |  Minecraft Education 26.32", alpha);

    float availW = ImGui::GetContentRegionAvail().x;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.095f, 0.135f, 0.85f * alpha));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    if (ImGui::BeginChild("##ClientInfo", ImVec2(availW, 195.0f), true)) {
        ImGui::Text("Client Version : Horizon v0.5");
        ImGui::Text("Target Game    : Minecraft Education 26.32 (UWP)");
        ImGui::Text("Graphics API   : %s (%ux%u @ %.0f FPS)", stats.backendName, stats.width, stats.height, stats.fps);
        ImGui::Separator();
        ImGui::TextDisabled("Keybindings");
        ImGui::BulletText("Right Shift / Insert  :  Toggle ClickGUI");
        ImGui::BulletText("ESC                   :  Close ClickGUI / HUD Editor");
        ImGui::BulletText("F8                    :  Toggle Master HUD");
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(1.0f, 10.0f));
    if (UiTheme::PillButton("Save Config", ImVec2(130.0f, 36.0f), true, alpha)) {
        Config::Save();
        ShowToast("Configuration saved");
    }
    ImGui::SameLine(0.0f, 10.0f);
    if (UiTheme::PillButton("Reload Config", ImVec2(135.0f, 36.0f), false, alpha)) {
        if (Config::Load()) ShowToast("Configuration reloaded");
        else ShowToast("No saved config found");
    }
    ImGui::SameLine(0.0f, 10.0f);
    if (UiTheme::PillButton("Reset All Defaults", ImVec2(155.0f, 36.0f), false, alpha)) {
        ModuleManager::ResetDefaults();
        ModuleManager::ApplyDefaultLayout(stats.width, stats.height);
        Config::Save();
        ShowToast("Defaults & layout restored");
    }
}

} // namespace

void ClickGui::ShowToast(const char* msg) {
    ShowToastInternal(msg);
}

void ClickGui::Render(const FrameStats& stats) {
    float dt = ImGui::GetIO().DeltaTime;

    if (InputManager::IsHudEditMode()) {
        g_openAnim = UiTheme::ExpLerp(g_openAnim, 0.0f, 18.0f, dt);
        RenderHudEditOverlay(stats);
        RenderToast(stats);
        return;
    }

    g_editAnim = UiTheme::ExpLerp(g_editAnim, 0.0f, 18.0f, dt);

    bool menuOpen = InputManager::IsMenuOpen();
    g_openAnim = UiTheme::ExpLerp(g_openAnim, menuOpen ? 1.0f : 0.0f, 16.0f, dt);
    if (g_openAnim < 0.01f) {
        RenderToast(stats);
        return;
    }

    g_tabFade = UiTheme::ExpLerp(g_tabFade, 1.0f, 14.0f, dt);

    ImVec2 vp(static_cast<float>(stats.width), static_cast<float>(stats.height));
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), vp, IM_COL32(6, 5, 11, static_cast<int>(138.0f * g_openAnim)));

    // Responsive flat Flarial-style modal dimensions (constant size -> zero layout reflow jitter!)
    float autoScale = UiTheme::ComputeAutoScale(stats.height);
    float baseW = std::clamp(900.0f * autoScale, 680.0f, vp.x - 48.0f);
    float baseH = std::clamp(560.0f * autoScale, 440.0f, vp.y - 48.0f);
    float slideOffset = (1.0f - g_openAnim) * 14.0f;

    ImGui::SetNextWindowSize(ImVec2(baseW, baseH), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2(vp.x * 0.5f, vp.y * 0.5f + slideOffset), ImGuiCond_Always, ImVec2(0.5f, 0.5f));

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, g_openAnim);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.055f, 0.055f, 0.063f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.08f));

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove;
    if (!menuOpen) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    const auto& f = UiTheme::Fonts();
    if (ImGui::Begin("##HorizonClickGui", nullptr, flags)) {
        float sidebarW = std::clamp(190.0f * autoScale, 168.0f, 210.0f);

        // ---------- Left Navigation Sidebar ----------
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.071f, 0.071f, 0.082f, 1.00f));
        if (ImGui::BeginChild("##Sidebar", ImVec2(sidebarW, 0.0f), false)) {
            ImDrawList* sdl = ImGui::GetWindowDrawList();
            ImVec2 sp = ImGui::GetWindowPos();
            ImVec2 ss = ImGui::GetWindowSize();

            // Clean 1px right divider line
            sdl->AddLine(ImVec2(sp.x + ss.x - 1.0f, sp.y), ImVec2(sp.x + ss.x - 1.0f, sp.y + ss.y),
                         IM_COL32(255, 255, 255, static_cast<int>(16.0f * g_openAnim)), 1.0f);

            // Minimal clean title (no clutter subtitle or glowing logo)
            sdl->AddText(f.title, f.title->FontSize * 0.88f, ImVec2(sp.x + 20.0f, sp.y + 24.0f),
                         IM_COL32(246, 246, 250, static_cast<int>(255.0f * g_openAnim)), "Horizon");

            // Navigation items with window-local sliding indicator
            const char* tabs[] = {"Modules", "Appearance", "SDK", "Settings"};
            const float navStartY = 74.0f;
            const float navItemH = 38.0f;
            const float navGap = 4.0f;
            float targetLocalY = navStartY + static_cast<float>(g_activeTab) * (navItemH + navGap);
            if (!g_navIndicatorInit) {
                g_navIndicatorY = targetLocalY;
                g_navIndicatorInit = true;
            } else {
                g_navIndicatorY = UiTheme::ExpLerp(g_navIndicatorY, targetLocalY, 20.0f, dt);
            }
            float indScreenY = sp.y + g_navIndicatorY;

            // Flat active pill background + left accent bar
            sdl->AddRectFilled(
                ImVec2(sp.x + 12.0f, indScreenY),
                ImVec2(sp.x + ss.x - 12.0f, indScreenY + navItemH),
                UiTheme::ToU32(UiTheme::Accent(0.16f * g_openAnim)), 7.0f);
            sdl->AddRectFilled(
                ImVec2(sp.x + 12.0f, indScreenY + 8.0f),
                ImVec2(sp.x + 15.0f, indScreenY + navItemH - 8.0f),
                UiTheme::ToU32(UiTheme::AccentBright(g_openAnim)), 1.5f);

            for (int i = 0; i < 4; ++i) {
                float y = navStartY + static_cast<float>(i) * (navItemH + navGap);
                ImGui::SetCursorPos(ImVec2(12.0f, y));
                ImGui::PushID(i);
                bool clicked = ImGui::InvisibleButton("##nav", ImVec2(ss.x - 24.0f, navItemH));
                bool hov = ImGui::IsItemHovered();
                if (clicked && g_activeTab != i) {
                    g_activeTab = i;
                    g_selectedModuleKey.clear();
                    g_tabFade = 0.0f;
                }
                ImGui::PopID();

                bool active = (g_activeTab == i);
                if (hov && !active) {
                    sdl->AddRectFilled(
                        ImVec2(sp.x + 12.0f, sp.y + y),
                        ImVec2(sp.x + ss.x - 12.0f, sp.y + y + navItemH),
                        IM_COL32(255, 255, 255, static_cast<int>(12.0f * g_openAnim)), 10.0f);
                }

                ImU32 iconCol = active
                    ? UiTheme::ToU32(UiTheme::AccentBright(g_openAnim))
                    : IM_COL32(168, 164, 188, static_cast<int>((hov ? 255.0f : 210.0f) * g_openAnim));
                UiTheme::DrawNavIcon(sdl, i, ImVec2(sp.x + 34.0f, sp.y + y + navItemH * 0.5f), 17.0f, iconCol);

                ImFont* nf = active ? f.bold : f.regular;
                ImU32 txtCol = active
                    ? IM_COL32(252, 251, 255, static_cast<int>(255.0f * g_openAnim))
                    : IM_COL32(182, 178, 202, static_cast<int>((hov ? 255.0f : 220.0f) * g_openAnim));
                sdl->AddText(nf, nf->FontSize * 0.94f,
                             ImVec2(sp.x + 54.0f, sp.y + y + (navItemH - nf->FontSize * 0.94f) * 0.5f),
                             txtCol, tabs[i]);
            }

            // Bottom Quick Action: Edit HUD
            float bottomY = ss.y - 52.0f;
            ImGui::SetCursorPos(ImVec2(12.0f, bottomY));
            if (UiTheme::PillButton("Edit HUD", ImVec2(ss.x - 24.0f, 34.0f), true, g_openAnim)) {
                InputManager::SetHudEditMode(true);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 0.0f);

        // ---------- Main Content Area ----------
        float contentAlpha = g_openAnim * (0.25f + 0.75f * g_tabFade);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f, 20.0f));
        if (ImGui::BeginChild("##Content", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_AlwaysUseWindowPadding)) {
            if (g_activeTab == 0) {
                RenderModulesTab(contentAlpha);
            } else if (g_activeTab == 1) {
                RenderAppearanceTab(stats, contentAlpha);
            } else if (g_activeTab == 2) {
                RenderSdkTab(contentAlpha);
            } else {
                RenderSettingsTab(stats, contentAlpha);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);

    RenderToast(stats);
}

} // namespace horizon
