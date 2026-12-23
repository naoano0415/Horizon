#include "ui/hud.h"

#include "input/input_manager.h"
#include "modules/module_manager.h"
#include "sdk/game_sdk.h"
#include "ui/click_gui.h"
#include "ui/ui_theme.h"

#include <imgui.h>
#include <windows.h>

namespace horizon {

namespace {
bool g_prevF8Down = false;
}

void Hud::ApplyStyle() {
    UiTheme::LoadFonts();
    UiTheme::ApplyBaseStyle();
}

void Hud::ToggleVisible() {
    auto& theme = ModuleManager::GetTheme();
    theme.masterHudVisible = !theme.masterHudVisible;
    ClickGui::ShowToast(theme.masterHudVisible ? "HUD Shown (F8)" : "HUD Hidden (F8)");
}

bool Hud::IsVisible() {
    return ModuleManager::GetTheme().masterHudVisible;
}

void Hud::UpdateAndRender(const FrameStats& stats) {
    bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (f8Down && !g_prevF8Down) {
        ToggleVisible();
    }
    g_prevF8Down = f8Down;

    if (HudModule* fb = ModuleManager::FindByKey("fullbright")) {
        sdk::GameSdk::UpdateFullbright(fb->enabled, fb->fullbrightGamma);
    }

    if (HudModule* zm = ModuleManager::FindByKey("zoom")) {
        bool inGame = !InputManager::IsMenuOpen() &&
                      !InputManager::IsHudEditMode() &&
                      (!sdk::GameSdk::HasScreenInfo() || sdk::GameSdk::IsHudScreen());
        bool held = inGame && ((GetAsyncKeyState(zm->zoomKey) & 0x8000) != 0);
        sdk::GameSdk::UpdateZoom(zm->enabled, held, zm->zoomFov, zm->smoothZoom, ImGui::GetIO().DeltaTime);
    }

    if (HudModule* gs = ModuleManager::FindByKey("gui_scale")) {
        sdk::GameSdk::UpdateGuiScale(gs->enabled, gs->guiScaleValue, stats.width, stats.height);
    }

    if (HudModule* tc = ModuleManager::FindByKey("time_changer")) {
        sdk::GameSdk::UpdateTimeChanger(tc->enabled, tc->timeValue);
    }

    if (HudModule* bo = ModuleManager::FindByKey("block_outline")) {
        sdk::GameSdk::UpdateBlockOutline(bo->enabled, bo->outlineColor,
                                         bo->outlineFill, bo->outlineFillColor,
                                         bo->outlineRainbow);
    }

    ModuleManager::RenderHudModules(stats, InputManager::IsHudEditMode());
    ClickGui::Render(stats);
}

} // namespace horizon
