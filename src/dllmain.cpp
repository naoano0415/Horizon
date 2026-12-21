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
// EducationDLL ModMenu API v2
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
    edumod::CopyWide(outInfo->version, L"0.4.0");
    edumod::CopyWide(outInfo->author, L"naoano0415");
    edumod::CopyWide(outInfo->description,
        L"DirectX 11/12 フック & ImGui HUD クライアント Mod。FPS/CPS/Keystrokes/ArmorHUD/Zoom/Fullbright 等を管理できます。");
    edumod::CopyWide(outInfo->homepage, L"https://github.com/naoano0415/Horizon");
    outInfo->flags = EDUMOD_FLAG_HAS_CONFIG;
    return 1;
}

EDUMOD_EXPORT int WINAPI EduMod_RegisterConfig(const EduModConfigHost* host, void* hostCtx) {
    if (!host || !hostCtx) return 0;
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
    b.Choice(L"hud_font_style", L"HUD フォントスタイル",
        L"Modern (Segoe) または Minecraft (Mojangles) を選択できます。",
        theme.hudFontStyle, { L"Modern (Segoe)", L"Minecraft (Mojangles)" });
    b.Bool(L"master_hud", L"HUD 全体を表示 (Master HUD)",
        L"オフにするとすべての Horizon HUD を一時非表示にします。", theme.masterHudVisible);
    b.Bool(L"hud_text_shadow", L"HUD テキストのドロップシャドウ",
        L"文字に視認性向上用の影を付けます。", theme.hudTextShadow);
    b.Bool(L"hud_accent_bar", L"HUD パネルのアクセントバー",
        L"各 HUD カードの左端にテーマカラーのラインを表示します。", theme.hudAccentBar);

    if (auto* zoom = horizon::ModuleManager::FindByKey("zoom")) {
        b.Category(L"Zoom / 便利機能");
        b.Keybind(L"zoom_key", L"Zoom キー",
            L"長押ししている間ズームするキーです（初期値: C）。", zoom->zoomKey);
        b.FloatSlider(L"zoom_fov", L"Zoom FOV",
            L"ズーム時の視野角（小さいほど高倍率: 10 〜 60）。", zoom->zoomFov, 10.0, 60.0, 1.0);
        b.Bool(L"smooth_zoom", L"スムーズズーム",
            L"ズーム時の視野角変化を滑らかに補間します。", zoom->smoothZoom);
    }

    if (auto* ts = horizon::ModuleManager::FindByKey("toggle_sprint")) {
        b.Keybind(L"sprint_toggle_key", L"Sprint 切替キー",
            L"ToggleSprint を切り替えるキーです（初期値: 左 Ctrl）。", ts->sprintToggleKey);
        b.Bool(L"auto_sprint", L"AutoSprint（常時ダッシュ）",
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
        b.Bool(L"limit_left", L"左クリック CPS 制限を有効にする",
            L"最大左クリック速度を制限します。", cps->limitLeftCps);
        b.IntSlider(L"max_left_cps", L"左クリック上限 (CPS)",
            L"1 秒あたりの最大左クリック数（1 〜 30）。", cps->maxLeftCps, 1, 30, 1);
        b.Bool(L"limit_right", L"右クリック CPS 制限を有効にする",
            L"最大右クリック速度を制限します。", cps->limitRightCps);
        b.IntSlider(L"max_right_cps", L"右クリック上限 (CPS)",
            L"1 秒あたりの最大右クリック数（1 〜 30）。", cps->maxRightCps, 1, 30, 1);
    }

    b.Category(L"モジュール ON / OFF");
    for (const auto& m : horizon::ModuleManager::GetModules()) {
        std::wstring key = L"mod_" + Utf8ToWideLocal(m.key);
        std::wstring label = Utf8ToWideLocal(m.name);
        std::wstring desc = Utf8ToWideLocal(m.description);
        b.Bool(key.c_str(), label.c_str(), desc.c_str(), m.enabled);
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
