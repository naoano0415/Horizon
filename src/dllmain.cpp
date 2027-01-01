#include "core/config.h"
#include "core/hook_manager.h"
#include "core/logger.h"
#include "modules/module_manager.h"
#include "render/dx_hook.h"
#include "sdk/game_sdk.h"
#include "edu_mod_api.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

HMODULE g_selfModule = nullptr;

DWORD WINAPI HorizonInitThread(LPVOID) {
    horizon::Logger::Init();
    horizon::Logger::Info("=== Horizon v0.4 (Minecraft Education 26.32) starting ===");
    horizon::ModuleManager::Init();
    horizon::Config::Load();

    // Wait for DXGI and either D3D12 or D3D11 to be loaded by Minecraft / RenderDragon
    bool graphicsReady = false;
    for (int i = 0; i < 300; ++i) { // up to 30 seconds
        if (GetModuleHandleW(L"dxgi.dll") &&
            (GetModuleHandleW(L"d3d12.dll") || GetModuleHandleW(L"d3d11.dll"))) {
            graphicsReady = true;
            break;
        }
        Sleep(100);
    }

    if (!graphicsReady) {
        horizon::Logger::Error("Timed out waiting for dxgi/d3d11/d3d12 modules");
        return 1;
    }

    horizon::Logger::Info("Graphics modules detected (d3d12=%p, d3d11=%p, dxgi=%p)",
                          GetModuleHandleW(L"d3d12.dll"),
                          GetModuleHandleW(L"d3d11.dll"),
                          GetModuleHandleW(L"dxgi.dll"));

    if (!horizon::HookManager::Initialize()) {
        return 1;
    }

    if (!horizon::DxHook::Initialize()) {
        horizon::Logger::Error("DxHook::Initialize failed");
        return 1;
    }

    horizon::sdk::GameSdk::StartAsyncInit();
    horizon::Logger::Info("Horizon Step 4 (ClickGUI + HUD + Game SDK) ready");
    return 0;
}

} // namespace

// ============================================================================
// MCEE Util ModMenu API v3
// ============================================================================

namespace {

std::wstring Utf8ToWideLocal(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string WideToUtf8Local(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string JsonEscHorizon(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string FmtFloat(double v, int prec = 2) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return buf;
}

uint32_t PackRgbFromFloat(const float c[4]) {
    auto toByte = [](float f) -> uint32_t {
        float clamped = std::max(0.0f, std::min(1.0f, f));
        return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
    };
    return (toByte(c[0]) << 16) | (toByte(c[1]) << 8) | toByte(c[2]);
}

void UnpackRgbToFloat(uint32_t rgb, float out[4]) {
    out[0] = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    out[1] = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    out[2] = static_cast<float>(rgb & 0xFF) / 255.0f;
    out[3] = 1.0f;
}

void EnsureHorizonInitializedForOption() {
    if (horizon::ModuleManager::GetModules().empty()) {
        horizon::ModuleManager::Init();
    }
    horizon::Config::Load();
}

} // namespace

EDUMOD_EXPORT int WINAPI EduMod_GetInfo(EduModInfo* outInfo) {
    if (!outInfo || outInfo->structSize < sizeof(EduModInfo)) return 0;
    outInfo->apiVersion = EDUMOD_API_VERSION;
    edumod::CopyWide(outInfo->id, L"horizon");
    edumod::CopyWide(outInfo->name, L"Horizon");
    edumod::CopyWide(outInfo->version, L"1.3.0");
    edumod::CopyWide(outInfo->author, L"naoano0415");
    edumod::CopyWide(outInfo->description,
        L"DirectX 11/12 フック & ImGui HUD クライアント Mod。FPS/CPS/Keystrokes/ArmorHUD/Zoom/Fullbright 等を管理できます。");
    edumod::CopyWide(outInfo->homepage, L"https://github.com/naoano0415/Horizon");
    edumod::CopyWide(outInfo->iconPath, L"Horizon_icon.png");
    outInfo->flags = EDUMOD_FLAG_HAS_CONFIG | EDUMOD_FLAG_JSON_SCHEMA | EDUMOD_FLAG_HAS_PRESETS;
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_GetMenuSchema(wchar_t* outJson, int cap) {
    if (!outJson || cap <= 0) return 0;
    EnsureHorizonInitializedForOption();

    const auto& theme = horizon::ModuleManager::GetTheme();
    std::string cfgPath = WideToUtf8Local(horizon::Config::GetConfigPath());

    std::string json = "{\"tabs\":[";

    // Tab 1: Theme & Appearance
    json += "{\"id\":\"theme\",\"title\":\"テーマ / 外観\",\"controls\":[";
    json += "{\"type\":\"infoText\",\"title\":\"Horizon クライアント設定\",\"text\":\"設定ファイル: " +
            JsonEscHorizon(cfgPath.empty() ? "(未作成)" : cfgPath) +
            "\\nゲーム内でも ClickGUI からリアルタイムに設定を変更できます。\",\"style\":0},";
    json += "{\"type\":\"color\",\"key\":\"accent_color\",\"label\":\"アクセントカラー\",\"description\":\"ClickGUI や HUD アクセントバーで使用するテーマカラーです。\",\"value\":" + std::to_string(PackRgbFromFloat(theme.accentColor)) + ",\"includeAlpha\":false},";
    json += "{\"type\":\"floatSlider\",\"key\":\"ui_scale\",\"label\":\"UI 倍率\",\"description\":\"HUD 全体の拡大率（0.80 〜 1.40）。\",\"value\":" + FmtFloat(theme.uiScale) + ",\"min\":0.8,\"max\":1.4,\"step\":0.05,\"meta\":{\"unit\":\"x\"}},";
    json += "{\"type\":\"floatSlider\",\"key\":\"rounding\",\"label\":\"角丸の大きさ\",\"description\":\"HUD パネルやボタンの角丸半径（0 〜 20）。\",\"value\":" + FmtFloat(theme.rounding, 1) + ",\"min\":0,\"max\":20,\"step\":0.5,\"meta\":{\"unit\":\"px\"}},";
    json += "{\"type\":\"segmented\",\"key\":\"hud_font_style\",\"label\":\"HUD フォントスタイル\",\"description\":\"Modern (Segoe) または Minecraft (Mojangles) を選択できます。\",\"value\":" + std::to_string(theme.hudFontStyle) + ",\"options\":[\"Modern (Segoe)\",\"Minecraft (Mojangles)\"]},";
    json += "{\"type\":\"toggle\",\"key\":\"master_hud\",\"label\":\"HUD 全体を表示 (Master HUD)\",\"description\":\"オフにするとすべての Horizon HUD を一時非表示にします。\",\"value\":" + std::string(theme.masterHudVisible ? "true" : "false") + "},";
    json += "{\"type\":\"toggle\",\"key\":\"hud_text_shadow\",\"label\":\"HUD テキストのドロップシャドウ\",\"description\":\"文字に視認性向上用の影を付けます。\",\"value\":" + std::string(theme.hudTextShadow ? "true" : "false") + ",\"visibleWhen\":\"master_hud == true\"},";
    json += "{\"type\":\"toggle\",\"key\":\"hud_accent_bar\",\"label\":\"HUD パネルのアクセントバー\",\"description\":\"各 HUD カードの左端にテーマカラーのラインを表示します。\",\"value\":" + std::string(theme.hudAccentBar ? "true" : "false") + ",\"visibleWhen\":\"master_hud == true\"},";
    json += "{\"type\":\"button\",\"actionKey\":\"open_config\",\"label\":\"設定ファイルを直接開く\",\"description\":\"LOCALAPPDATA\\\\Horizon\\\\config.ini を既定のエディタで開きます。\",\"buttonText\":\"config.ini を開く\"}";
    json += "]},";

    // Tab 2: Features & Tuning
    json += "{\"id\":\"features\",\"title\":\"機能設定\",\"controls\":[";
    bool firstFeat = true;
    auto addComma = [&]() {
        if (!firstFeat) json += ",";
        firstFeat = false;
    };

    if (auto* zoom = horizon::ModuleManager::FindByKey("zoom")) {
        addComma();
        json += "{\"type\":\"category\",\"title\":\"Zoom / ToggleSprint\"}";
        addComma();
        json += "{\"type\":\"keybind\",\"key\":\"zoom_key\",\"label\":\"Zoom キー\",\"description\":\"長押ししている間ズームするキーです（初期値: C）。\",\"value\":" + std::to_string(zoom->zoomKey) + "}";
        addComma();
        json += "{\"type\":\"floatSlider\",\"key\":\"zoom_fov\",\"label\":\"Zoom FOV\",\"description\":\"ズーム時の視野角（小さいほど高倍率）。\",\"value\":" + FmtFloat(zoom->zoomFov, 1) + ",\"min\":10,\"max\":60,\"step\":1,\"meta\":{\"unit\":\"°\"}}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"smooth_zoom\",\"label\":\"スムーズズーム\",\"description\":\"ズーム時の視野角変化を滑らかに補間します。\",\"value\":" + std::string(zoom->smoothZoom ? "true" : "false") + "}";
    }
    if (auto* ts = horizon::ModuleManager::FindByKey("toggle_sprint")) {
        addComma();
        json += "{\"type\":\"keybind\",\"key\":\"sprint_toggle_key\",\"label\":\"Sprint 切替キー\",\"description\":\"ToggleSprint を切り替えるキーです（初期値: 左 Ctrl）。\",\"value\":" + std::to_string(ts->sprintToggleKey) + "}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"auto_sprint\",\"label\":\"AutoSprint（常時ダッシュ）\",\"description\":\"有効にすると前移動時に常にダッシュします。\",\"value\":" + std::string(ts->autoSprint ? "true" : "false") + "}";
    }
    if (auto* fb = horizon::ModuleManager::FindByKey("fullbright")) {
        addComma();
        json += "{\"type\":\"category\",\"title\":\"描画・ユーティリティ\"}";
        addComma();
        json += "{\"type\":\"floatSlider\",\"key\":\"fullbright_gamma\",\"label\":\"Fullbright 明るさ (Gamma)\",\"description\":\"暗い場所を明るくするガンマ倍率。\",\"value\":" + FmtFloat(fb->fullbrightGamma, 1) + ",\"min\":1,\"max\":100,\"step\":1}";
    }
    if (auto* gs = horizon::ModuleManager::FindByKey("gui_scale")) {
        addComma();
        json += "{\"type\":\"floatSlider\",\"key\":\"gui_scale_value\",\"label\":\"GUI Scale\",\"description\":\"Minecraft 側の GuiData スケール値。\",\"value\":" + FmtFloat(gs->guiScaleValue, 2) + ",\"min\":0.5,\"max\":4.0,\"step\":0.1,\"meta\":{\"unit\":\"x\"}}";
    }
    if (auto* tc = horizon::ModuleManager::FindByKey("time_changer")) {
        addComma();
        json += "{\"type\":\"floatSlider\",\"key\":\"time_value\",\"label\":\"Time Changer 時刻\",\"description\":\"0=日の出 / 6000=昼 / 12000=夕方 / 18000=夜。\",\"value\":" + FmtFloat(tc->timeValue, 0) + ",\"min\":0,\"max\":24000,\"step\":500}";
    }
    if (auto* bo = horizon::ModuleManager::FindByKey("block_outline")) {
        addComma();
        json += "{\"type\":\"color\",\"key\":\"outline_color\",\"label\":\"Block Outline 枠線カラー\",\"description\":\"選択中ブロックのアウトライン色です。\",\"value\":" + std::to_string(PackRgbFromFloat(bo->outlineColor)) + ",\"includeAlpha\":false}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"outline_fill\",\"label\":\"Block Outline 塗りつぶし\",\"description\":\"選択ブロックを半透明で塗りつぶします。\",\"value\":" + std::string(bo->outlineFill ? "true" : "false") + "}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"outline_rainbow\",\"label\":\"Block Outline レインボー\",\"description\":\"枠線を自動で虹色に変化させます。\",\"value\":" + std::string(bo->outlineRainbow ? "true" : "false") + "}";
    }
    if (auto* cps = horizon::ModuleManager::FindByKey("cps_limiter")) {
        addComma();
        json += "{\"type\":\"category\",\"title\":\"CPS リミッター\"}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"limit_left\",\"label\":\"左クリック CPS 制限\",\"description\":\"最大左クリック速度を制限します。\",\"value\":" + std::string(cps->limitLeftCps ? "true" : "false") + "}";
        addComma();
        json += "{\"type\":\"intSlider\",\"key\":\"max_left_cps\",\"label\":\"左クリック上限\",\"description\":\"1 秒あたりの最大左クリック数。\",\"value\":" + std::to_string(cps->maxLeftCps) + ",\"min\":1,\"max\":30,\"step\":1,\"meta\":{\"unit\":\"CPS\"},\"visibleWhen\":\"limit_left == true\"}";
        addComma();
        json += "{\"type\":\"toggle\",\"key\":\"limit_right\",\"label\":\"右クリック CPS 制限\",\"description\":\"最大右クリック速度を制限します。\",\"value\":" + std::string(cps->limitRightCps ? "true" : "false") + "}";
        addComma();
        json += "{\"type\":\"intSlider\",\"key\":\"max_right_cps\",\"label\":\"右クリック上限\",\"description\":\"1 秒あたりの最大右クリック数。\",\"value\":" + std::to_string(cps->maxRightCps) + ",\"min\":1,\"max\":30,\"step\":1,\"meta\":{\"unit\":\"CPS\"},\"visibleWhen\":\"limit_right == true\"}";
    }
    json += "]},";

    // Tab 3: Modules ON / OFF grouped by category
    json += "{\"id\":\"modules\",\"title\":\"モジュール一覧\",\"controls\":[";
    bool firstMod = true;
    auto emitCategory = [&](horizon::ModuleCategory cat, const char* title) {
        if (!firstMod) json += ",";
        firstMod = false;
        json += "{\"type\":\"category\",\"title\":\"" + JsonEscHorizon(title) + "\"}";
        for (const auto& m : horizon::ModuleManager::GetModules()) {
            if (m.category != cat) continue;
            json += ",{\"type\":\"toggle\",\"key\":\"mod_" + JsonEscHorizon(m.key) +
                    "\",\"label\":\"" + JsonEscHorizon(m.name) +
                    "\",\"description\":\"" + JsonEscHorizon(m.description) +
                    "\",\"value\":" + std::string(m.enabled ? "true" : "false") + "}";
        }
    };
    emitCategory(horizon::ModuleCategory::Hud, "HUD モジュール");
    emitCategory(horizon::ModuleCategory::PvP, "PvP モジュール");
    emitCategory(horizon::ModuleCategory::Utility, "ユーティリティ");
    json += "]}";

    json += "]}";
    edumod::CopyWideBuf(outJson, cap, Utf8ToWideLocal(json).c_str());
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_RegisterConfig(const EduModConfigHost* host, void* hostCtx) {
    if (!host || host->apiVersion < 1) return 0;
    EnsureHorizonInitializedForOption();

    const auto& theme = horizon::ModuleManager::GetTheme();
    edumod::ConfigBuilder b(host, hostCtx);

    std::wstring cfgPath = horizon::Config::GetConfigPath();
    std::wstring info = L"設定ファイル: " + (cfgPath.empty() ? L"(未作成)" : cfgPath) +
        L"\nゲーム内でも ClickGUI からリアルタイムに設定を変更できます。";
    b.InfoText(L"Horizon 設定", info.c_str(), EDUMOD_INFO_NOTE);

    b.Category(L"テーマ / 外観");
    b.Color(L"accent_color", L"アクセントカラー",
        L"ClickGUI や HUD アクセントバーで使用するテーマカラーです。",
        PackRgbFromFloat(theme.accentColor), false);
    b.FloatSlider(L"ui_scale", L"UI 倍率 (ui_scale)",
        L"HUD 全体の拡大率（0.80 〜 1.40）。", theme.uiScale, 0.80, 1.40, 0.05);
    b.FloatSlider(L"rounding", L"角丸の大きさ (rounding)",
        L"HUD パネルやボタンの角丸半径（0 〜 20）。", theme.rounding, 0.0, 20.0, 0.5);
    b.Segmented(L"hud_font_style", L"HUD フォントスタイル",
        L"Modern (Segoe) または Minecraft (Mojangles) を選択できます。",
        theme.hudFontStyle, { L"Modern (Segoe)", L"Minecraft (Mojangles)" });
    b.Toggle(L"master_hud", L"HUD 全体を表示 (Master HUD)",
        L"オフにするとすべての Horizon HUD を一時非表示にします。", theme.masterHudVisible);
    b.Toggle(L"hud_text_shadow", L"HUD テキストのドロップシャドウ",
        L"文字に視認性向上用の影を付けます。", theme.hudTextShadow);
    b.Toggle(L"hud_accent_bar", L"HUD パネルのアクセントバー",
        L"各 HUD カードの左端にテーマカラーのラインを表示します。", theme.hudAccentBar);

    if (auto* zoom = horizon::ModuleManager::FindByKey("zoom")) {
        b.Category(L"Zoom / 便利機能");
        b.Keybind(L"zoom_key", L"Zoom キー",
            L"長押ししている間ズームするキーです（初期値: C）。", zoom->zoomKey);
        b.FloatSlider(L"zoom_fov", L"Zoom FOV",
            L"ズーム時の視野角（小さいほど高倍率: 10 〜 60）。", zoom->zoomFov, 10.0, 60.0, 1.0);
        b.Toggle(L"smooth_zoom", L"スムーズズーム",
            L"ズーム時の視野角変化を滑らかに補間します。", zoom->smoothZoom);
    }

    if (auto* ts = horizon::ModuleManager::FindByKey("toggle_sprint")) {
        b.Keybind(L"sprint_toggle_key", L"Sprint 切替キー",
            L"ToggleSprint を切り替えるキーです（初期値: 左 Ctrl）。", ts->sprintToggleKey);
        b.Toggle(L"auto_sprint", L"AutoSprint（常時ダッシュ）",
            L"有効にすると前移動時に常にダッシュします。", ts->autoSprint);
    }

    if (auto* fb = horizon::ModuleManager::FindByKey("fullbright")) {
        b.FloatSlider(L"fullbright_gamma", L"Fullbright 明るさ (Gamma)",
            L"暗い場所を明るくするガンマ倍率（1 〜 100）。", fb->fullbrightGamma, 1.0, 100.0, 1.0);
    }

    if (auto* gs = horizon::ModuleManager::FindByKey("gui_scale")) {
        b.FloatSlider(L"gui_scale_value", L"GUI Scale",
            L"Minecraft 側の GuiData スケール値（0.50 〜 4.00）。", gs->guiScaleValue, 0.50, 4.00, 0.10);
    }

    if (auto* cps = horizon::ModuleManager::FindByKey("cps_limiter")) {
        b.Category(L"CPS リミッター");
        b.Toggle(L"limit_left", L"左クリック CPS 制限を有効にする",
            L"最大左クリック速度を制限します。", cps->limitLeftCps);
        b.IntSlider(L"max_left_cps", L"左クリック上限 (CPS)",
            L"1 秒あたりの最大左クリック数（1 〜 30）。", cps->maxLeftCps, 1, 30, 1);
        b.Toggle(L"limit_right", L"右クリック CPS 制限を有効にする",
            L"最大右クリック速度を制限します。", cps->limitRightCps);
        b.IntSlider(L"max_right_cps", L"右クリック上限 (CPS)",
            L"1 秒あたりの最大右クリック数（1 〜 30）。", cps->maxRightCps, 1, 30, 1);
    }

    b.Category(L"モジュール ON / OFF");
    for (const auto& m : horizon::ModuleManager::GetModules()) {
        std::wstring key = L"mod_" + Utf8ToWideLocal(m.key);
        std::wstring label = Utf8ToWideLocal(m.name);
        std::wstring desc = Utf8ToWideLocal(m.description);
        b.Toggle(key.c_str(), label.c_str(), desc.c_str(), m.enabled);
    }

    b.Category(L"ツール");
    b.Button(L"open_config", L"設定ファイルを直接開く",
        L"LOCALAPPDATA\\Horizon\\config.ini を既定のエディタで開きます。", L"config.ini を開く");
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_SaveConfig(const EduModConfigValues* values, wchar_t* outErrorMsg, int outErrorMsgCap) {
    if (!values) {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"設定値の取得に失敗しました。");
        return 0;
    }
    EnsureHorizonInitializedForOption();
    edumod::ConfigReader r(values);

    auto& theme = horizon::ModuleManager::GetTheme();
    UnpackRgbToFloat(r.Color(L"accent_color", PackRgbFromFloat(theme.accentColor)), theme.accentColor);
    theme.uiScale = static_cast<float>(r.Float(L"ui_scale", theme.uiScale));
    theme.rounding = static_cast<float>(r.Float(L"rounding", theme.rounding));
    theme.hudFontStyle = r.Choice(L"hud_font_style", theme.hudFontStyle);
    theme.masterHudVisible = r.Bool(L"master_hud", theme.masterHudVisible);
    theme.hudTextShadow = r.Bool(L"hud_text_shadow", theme.hudTextShadow);
    theme.hudAccentBar = r.Bool(L"hud_accent_bar", theme.hudAccentBar);

    if (auto* zoom = horizon::ModuleManager::FindByKey("zoom")) {
        zoom->zoomKey = r.Keybind(L"zoom_key", zoom->zoomKey);
        zoom->zoomFov = static_cast<float>(r.Float(L"zoom_fov", zoom->zoomFov));
        zoom->smoothZoom = r.Bool(L"smooth_zoom", zoom->smoothZoom);
    }
    if (auto* ts = horizon::ModuleManager::FindByKey("toggle_sprint")) {
        ts->sprintToggleKey = r.Keybind(L"sprint_toggle_key", ts->sprintToggleKey);
        ts->autoSprint = r.Bool(L"auto_sprint", ts->autoSprint);
    }
    if (auto* fb = horizon::ModuleManager::FindByKey("fullbright")) {
        fb->fullbrightGamma = static_cast<float>(r.Float(L"fullbright_gamma", fb->fullbrightGamma));
    }
    if (auto* gs = horizon::ModuleManager::FindByKey("gui_scale")) {
        gs->guiScaleValue = static_cast<float>(r.Float(L"gui_scale_value", gs->guiScaleValue));
    }
    if (auto* tc = horizon::ModuleManager::FindByKey("time_changer")) {
        tc->timeValue = static_cast<float>(r.Float(L"time_value", tc->timeValue));
    }
    if (auto* bo = horizon::ModuleManager::FindByKey("block_outline")) {
        UnpackRgbToFloat(r.Color(L"outline_color", PackRgbFromFloat(bo->outlineColor)), bo->outlineColor);
        bo->outlineFill = r.Bool(L"outline_fill", bo->outlineFill);
        bo->outlineRainbow = r.Bool(L"outline_rainbow", bo->outlineRainbow);
    }
    if (auto* cps = horizon::ModuleManager::FindByKey("cps_limiter")) {
        cps->limitLeftCps = r.Bool(L"limit_left", cps->limitLeftCps);
        cps->maxLeftCps = r.Int(L"max_left_cps", cps->maxLeftCps);
        cps->limitRightCps = r.Bool(L"limit_right", cps->limitRightCps);
        cps->maxRightCps = r.Int(L"max_right_cps", cps->maxRightCps);
    }

    for (auto& m : horizon::ModuleManager::GetModules()) {
        std::wstring key = L"mod_" + Utf8ToWideLocal(m.key);
        m.enabled = r.Bool(key.c_str(), m.enabled);
    }

    if (!horizon::Config::Save()) {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"Horizon の config.ini 保存に失敗しました。");
        return 0;
    }
    edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"Horizon の設定を保存しました。");
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_OnAction(const wchar_t* actionKey, HWND parentHwnd, wchar_t* outMessage, int outMessageCap) {
    if (!actionKey) return 0;
    if (wcscmp(actionKey, L"open_config") == 0) {
        EnsureHorizonInitializedForOption();
        std::wstring path = horizon::Config::GetConfigPath();
        if (path.empty()) {
            edumod::CopyWideBuf(outMessage, outMessageCap, L"設定ファイルのパスを取得できませんでした。");
            return 0;
        }
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            horizon::Config::Save();
        }
        ShellExecuteW(parentHwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return 1;
    }
    return 0;
}

EDUMOD_EXPORT int WINAPI EduMod_ResetConfig(wchar_t* outErrorMsg, int outErrorMsgCap) {
    if (horizon::ModuleManager::GetModules().empty()) {
        horizon::ModuleManager::Init();
    }
    horizon::ModuleManager::ResetDefaults();
    if (!horizon::Config::Save()) {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"Horizon の初期設定保存に失敗しました。");
        return 0;
    }
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_GetPresets(wchar_t* outJson, int cap) {
    const wchar_t* presets = LR"JSON([
        {"id": "default", "name": "標準レイアウト"},
        {"id": "pvp", "name": "PvP 向け (FPS/CPS/Keystrokes/Armor)"},
        {"id": "minimal", "name": "ミニマル (FPS + 座標のみ)"}
    ])JSON";
    edumod::CopyWideBuf(outJson, cap, presets);
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_ApplyPreset(const wchar_t* presetId, wchar_t* outErrorMsg, int outErrorMsgCap) {
    if (!presetId) return 0;
    EnsureHorizonInitializedForOption();
    if (wcscmp(presetId, L"default") == 0) {
        horizon::ModuleManager::ResetDefaults();
    } else if (wcscmp(presetId, L"pvp") == 0) {
        auto& theme = horizon::ModuleManager::GetTheme();
        theme.masterHudVisible = true;
        theme.hudFontStyle = 1;
        for (auto& m : horizon::ModuleManager::GetModules()) {
            m.enabled = (m.key == "fps" || m.key == "cps" || m.key == "keystrokes" ||
                         m.key == "armor_hud" || m.key == "toggle_sprint" || m.key == "zoom" ||
                         m.key == "fullbright" || m.key == "block_outline");
        }
    } else if (wcscmp(presetId, L"minimal") == 0) {
        auto& theme = horizon::ModuleManager::GetTheme();
        theme.masterHudVisible = true;
        for (auto& m : horizon::ModuleManager::GetModules()) {
            m.enabled = (m.key == "fps" || m.key == "coordinates" || m.key == "zoom");
        }
    } else {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"不明なプリセットです。");
        return 0;
    }
    if (!horizon::Config::Save()) {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"プリセットの保存に失敗しました。");
        return 0;
    }
    edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"プリセットを適用しました。");
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_ExportConfig(wchar_t* outJson, int cap) {
    EnsureHorizonInitializedForOption();
    const auto& theme = horizon::ModuleManager::GetTheme();
    std::string json = "{\n";
    json += "  \"accent_color\": " + std::to_string(PackRgbFromFloat(theme.accentColor)) + ",\n";
    json += "  \"ui_scale\": " + FmtFloat(theme.uiScale) + ",\n";
    json += "  \"rounding\": " + FmtFloat(theme.rounding, 1) + ",\n";
    json += "  \"hud_font_style\": " + std::to_string(theme.hudFontStyle) + ",\n";
    json += "  \"master_hud\": " + std::string(theme.masterHudVisible ? "true" : "false") + ",\n";
    json += "  \"hud_text_shadow\": " + std::string(theme.hudTextShadow ? "true" : "false") + ",\n";
    json += "  \"hud_accent_bar\": " + std::string(theme.hudAccentBar ? "true" : "false");
    for (const auto& m : horizon::ModuleManager::GetModules()) {
        json += ",\n  \"mod_" + JsonEscHorizon(m.key) + "\": " + std::string(m.enabled ? "true" : "false");
    }
    json += "\n}\n";
    edumod::CopyWideBuf(outJson, cap, Utf8ToWideLocal(json).c_str());
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_ImportConfig(const wchar_t* jsonStr, wchar_t* outErrorMsg, int outErrorMsgCap) {
    if (!jsonStr) return 0;
    EnsureHorizonInitializedForOption();
    std::string raw = WideToUtf8Local(jsonStr);

    auto findBool = [&](const std::string& k, bool def) {
        size_t p = raw.find("\"" + k + "\"");
        if (p == std::string::npos) return def;
        p = raw.find(':', p);
        if (p == std::string::npos) return def;
        ++p;
        while (p < raw.size() && (raw[p] == ' ' || raw[p] == '\t')) ++p;
        if (raw.compare(p, 4, "true") == 0) return true;
        if (raw.compare(p, 5, "false") == 0) return false;
        return def;
    };
    auto findNum = [&](const std::string& k, double def) {
        size_t p = raw.find("\"" + k + "\"");
        if (p == std::string::npos) return def;
        p = raw.find(':', p);
        if (p == std::string::npos) return def;
        return std::strtod(raw.c_str() + p + 1, nullptr);
    };

    auto& theme = horizon::ModuleManager::GetTheme();
    UnpackRgbToFloat(static_cast<uint32_t>(findNum("accent_color", PackRgbFromFloat(theme.accentColor))), theme.accentColor);
    theme.uiScale = static_cast<float>(findNum("ui_scale", theme.uiScale));
    theme.rounding = static_cast<float>(findNum("rounding", theme.rounding));
    theme.hudFontStyle = static_cast<int>(findNum("hud_font_style", theme.hudFontStyle));
    theme.masterHudVisible = findBool("master_hud", theme.masterHudVisible);
    theme.hudTextShadow = findBool("hud_text_shadow", theme.hudTextShadow);
    theme.hudAccentBar = findBool("hud_accent_bar", theme.hudAccentBar);

    for (auto& m : horizon::ModuleManager::GetModules()) {
        m.enabled = findBool("mod_" + m.key, m.enabled);
    }

    if (!horizon::Config::Save()) {
        edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"Horizon の config.ini 保存に失敗しました。");
        return 0;
    }
    edumod::CopyWideBuf(outErrorMsg, outErrorMsgCap, L"設定をインポートしました。");
    return 1;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);
        if (EduMod_IsOptionHost()) {
            return TRUE;
        }
        HANDLE hThread = CreateThread(nullptr, 0, HorizonInitThread, nullptr, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (!EduMod_IsOptionHost()) {
            horizon::sdk::GameSdk::Shutdown();
            horizon::DxHook::Shutdown();
            horizon::HookManager::Shutdown();
            horizon::Logger::Shutdown();
        }
    }
    return TRUE;
}
