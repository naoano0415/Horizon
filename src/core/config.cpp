#include "core/config.h"

#include "core/logger.h"
#include "modules/module_manager.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace horizon {

namespace {

std::wstring ResolveConfigPath() {
    // Prefer LOCALAPPDATA (maps to UWP package LocalState/AC\Local, persistent across reboots),
    // fallback to GetTempPathW (UWP AC\Temp).
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(_countof(buf)));
    std::wstring baseDir;
    if (len > 0 && len < _countof(buf)) {
        baseDir = std::wstring(buf, len) + L"\\Horizon";
        if (CreateDirectoryW(baseDir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) {
            return baseDir + L"\\config.ini";
        }
    }

    len = GetTempPathW(static_cast<DWORD>(_countof(buf)), buf);
    if (len > 0 && len < _countof(buf)) {
        baseDir = std::wstring(buf, len) + L"Horizon";
        CreateDirectoryW(baseDir.c_str(), nullptr);
        return baseDir + L"\\config.ini";
    }
    return L"";
}

std::wstring g_configPath;

} // namespace

std::wstring Config::GetConfigPath() {
    if (g_configPath.empty()) {
        g_configPath = ResolveConfigPath();
    }
    return g_configPath;
}

bool Config::Save() {
    std::wstring path = GetConfigPath();
    if (path.empty()) return false;

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"w") != 0 || !f) {
        Logger::Error("Config::Save failed to open file");
        return false;
    }

    const auto& theme = ModuleManager::GetTheme();
    fprintf(f, "[theme]\n");
    fprintf(f, "accent=%.4f,%.4f,%.4f,%.4f\n",
            theme.accentColor[0], theme.accentColor[1], theme.accentColor[2], theme.accentColor[3]);
    fprintf(f, "rounding=%.2f\n", theme.rounding);
    fprintf(f, "master_hud=%d\n", theme.masterHudVisible ? 1 : 0);
    fprintf(f, "hud_font_style=%d\n", theme.hudFontStyle);
    fprintf(f, "hud_text_shadow=%d\n", theme.hudTextShadow ? 1 : 0);
    fprintf(f, "hud_accent_bar=%d\n", theme.hudAccentBar ? 1 : 0);
    fprintf(f, "ui_scale=%.2f\n", theme.uiScale);
    fprintf(f, "layout_version=%d\n\n", theme.layoutVersion);

    for (const auto& m : ModuleManager::GetModules()) {
        fprintf(f, "[module.%s]\n", m.key.c_str());
        fprintf(f, "enabled=%d\n", m.enabled ? 1 : 0);
        fprintf(f, "x=%.1f\n", m.posX);
        fprintf(f, "y=%.1f\n", m.posY);
        fprintf(f, "scale=%.2f\n", m.scale);
        fprintf(f, "bg_alpha=%.2f\n", m.bgAlpha);
        fprintf(f, "border=%d\n", m.showBorder ? 1 : 0);
        if (m.id == ModuleId::Keystrokes) {
            fprintf(f, "show_cps=%d\n", m.showCpsInKeystrokes ? 1 : 0);
            fprintf(f, "show_space=%d\n", m.showSpacebar ? 1 : 0);
        } else if (m.id == ModuleId::CpsLimiter) {
            fprintf(f, "limit_left=%d\n", m.limitLeftCps ? 1 : 0);
            fprintf(f, "max_left_cps=%d\n", m.maxLeftCps);
            fprintf(f, "limit_right=%d\n", m.limitRightCps ? 1 : 0);
            fprintf(f, "max_right_cps=%d\n", m.maxRightCps);
            fprintf(f, "only_in_game=%d\n", m.cpsLimitOnlyInGame ? 1 : 0);
        } else if (m.id == ModuleId::ToggleSprint) {
            fprintf(f, "auto_sprint=%d\n", m.autoSprint ? 1 : 0);
            fprintf(f, "sprint_toggle_key=%d\n", m.sprintToggleKey);
            fprintf(f, "show_sprint_hud=%d\n", m.showSprintHud ? 1 : 0);
        } else if (m.id == ModuleId::Fullbright) {
            fprintf(f, "fullbright_gamma=%.1f\n", m.fullbrightGamma);
        } else if (m.id == ModuleId::Zoom) {
            fprintf(f, "zoom_key=%d\n", m.zoomKey);
            fprintf(f, "zoom_fov=%.1f\n", m.zoomFov);
            fprintf(f, "smooth_zoom=%d\n", m.smoothZoom ? 1 : 0);
        } else if (m.id == ModuleId::ArmorHud) {
            fprintf(f, "armor_horizontal=%d\n", m.armorHorizontal ? 1 : 0);
            fprintf(f, "armor_show_percent=%d\n", m.armorShowPercent ? 1 : 0);
            fprintf(f, "armor_show_empty=%d\n", m.armorShowEmpty ? 1 : 0);
        } else if (m.id == ModuleId::GuiScale) {
            fprintf(f, "gui_scale_value=%.2f\n", m.guiScaleValue);
        } else if (m.id == ModuleId::TimeChanger) {
            fprintf(f, "time_value=%.1f\n", m.timeValue);
        } else if (m.id == ModuleId::BlockOutline) {
            fprintf(f, "outline_color=%.4f,%.4f,%.4f,%.4f\n",
                    m.outlineColor[0], m.outlineColor[1], m.outlineColor[2], m.outlineColor[3]);
            fprintf(f, "outline_fill=%d\n", m.outlineFill ? 1 : 0);
            fprintf(f, "outline_fill_color=%.4f,%.4f,%.4f,%.4f\n",
                    m.outlineFillColor[0], m.outlineFillColor[1], m.outlineFillColor[2], m.outlineFillColor[3]);
            fprintf(f, "outline_rainbow=%d\n", m.outlineRainbow ? 1 : 0);
        } else if (m.id == ModuleId::Tablist) {
            fprintf(f, "tablist_footer=%d\n", m.tablistShowFooter ? 1 : 0);
        }
        fprintf(f, "\n");
    }

    fclose(f);
    Logger::Info("Config saved");
    return true;
}

bool Config::Load() {
    std::wstring path = GetConfigPath();
    if (path.empty()) return false;

    std::ifstream in(path);
    if (!in.is_open()) {
        return false;
    }

    std::string section;
    std::string line;
    auto& theme = ModuleManager::GetTheme();
    int loadedLayoutVersion = 1;

    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);

        if (section == "theme") {
            if (k == "accent") {
                sscanf_s(v.c_str(), "%f,%f,%f,%f",
                         &theme.accentColor[0], &theme.accentColor[1],
                         &theme.accentColor[2], &theme.accentColor[3]);
            } else if (k == "rounding") {
                theme.rounding = std::strtof(v.c_str(), nullptr);
            } else if (k == "master_hud") {
                theme.masterHudVisible = (std::atoi(v.c_str()) != 0);
            } else if (k == "hud_font_style") {
                theme.hudFontStyle = std::atoi(v.c_str());
            } else if (k == "hud_text_shadow") {
                theme.hudTextShadow = (std::atoi(v.c_str()) != 0);
            } else if (k == "hud_accent_bar") {
                theme.hudAccentBar = (std::atoi(v.c_str()) != 0);
            } else if (k == "ui_scale") {
                theme.uiScale = std::strtof(v.c_str(), nullptr);
            } else if (k == "layout_version") {
                loadedLayoutVersion = std::atoi(v.c_str());
            }
        } else if (section.rfind("module.", 0) == 0) {
            std::string modKey = section.substr(7);
            HudModule* m = ModuleManager::FindByKey(modKey);
            if (!m) continue;

            if (k == "enabled") m->enabled = (std::atoi(v.c_str()) != 0);
            else if (k == "x") m->posX = std::strtof(v.c_str(), nullptr);
            else if (k == "y") m->posY = std::strtof(v.c_str(), nullptr);
            else if (k == "scale") m->scale = std::strtof(v.c_str(), nullptr);
            else if (k == "bg_alpha") m->bgAlpha = std::strtof(v.c_str(), nullptr);
            else if (k == "border") m->showBorder = (std::atoi(v.c_str()) != 0);
            else if (k == "show_cps") m->showCpsInKeystrokes = (std::atoi(v.c_str()) != 0);
            else if (k == "show_space") m->showSpacebar = (std::atoi(v.c_str()) != 0);
            else if (k == "limit_left") m->limitLeftCps = (std::atoi(v.c_str()) != 0);
            else if (k == "max_left_cps") m->maxLeftCps = std::atoi(v.c_str());
            else if (k == "limit_right") m->limitRightCps = (std::atoi(v.c_str()) != 0);
            else if (k == "max_right_cps") m->maxRightCps = std::atoi(v.c_str());
            else if (k == "only_in_game") m->cpsLimitOnlyInGame = (std::atoi(v.c_str()) != 0);
            else if (k == "auto_sprint") m->autoSprint = (std::atoi(v.c_str()) != 0);
            else if (k == "sprint_toggle_key") m->sprintToggleKey = std::atoi(v.c_str());
            else if (k == "show_sprint_hud") m->showSprintHud = (std::atoi(v.c_str()) != 0);
            else if (k == "fullbright_gamma") m->fullbrightGamma = std::strtof(v.c_str(), nullptr);
            else if (k == "zoom_key") m->zoomKey = std::atoi(v.c_str());
            else if (k == "zoom_fov") m->zoomFov = std::strtof(v.c_str(), nullptr);
            else if (k == "smooth_zoom") m->smoothZoom = (std::atoi(v.c_str()) != 0);
            else if (k == "armor_horizontal") m->armorHorizontal = (std::atoi(v.c_str()) != 0);
            else if (k == "armor_show_percent") m->armorShowPercent = (std::atoi(v.c_str()) != 0);
            else if (k == "armor_show_empty") m->armorShowEmpty = (std::atoi(v.c_str()) != 0);
            else if (k == "gui_scale_value") m->guiScaleValue = std::strtof(v.c_str(), nullptr);
            else if (k == "time_value") m->timeValue = std::strtof(v.c_str(), nullptr);
            else if (k == "outline_color") {
                sscanf_s(v.c_str(), "%f,%f,%f,%f",
                         &m->outlineColor[0], &m->outlineColor[1],
                         &m->outlineColor[2], &m->outlineColor[3]);
            } else if (k == "outline_fill") m->outlineFill = (std::atoi(v.c_str()) != 0);
            else if (k == "outline_fill_color") {
                sscanf_s(v.c_str(), "%f,%f,%f,%f",
                         &m->outlineFillColor[0], &m->outlineFillColor[1],
                         &m->outlineFillColor[2], &m->outlineFillColor[3]);
            } else if (k == "outline_rainbow") m->outlineRainbow = (std::atoi(v.c_str()) != 0);
            else if (k == "tablist_footer") m->tablistShowFooter = (std::atoi(v.c_str()) != 0);
        }
    }

    if (loadedLayoutVersion >= 2) {
        theme.layoutVersion = loadedLayoutVersion;
        ModuleManager::SetNeedsLayoutFit(false);
    } else {
        // Migrate old v1 stacked layout to the new Minecraft-native distributed layout
        theme.layoutVersion = 2;
        ModuleManager::SetNeedsLayoutFit(true);
    }

    Logger::Info("Config loaded (layout_version=%d)", loadedLayoutVersion);
    return true;
}

} // namespace horizon
