#include "core/config.h"
#include "core/hook_manager.h"
#include "core/logger.h"
#include "modules/module_manager.h"
#include "render/dx_hook.h"
#include "sdk/game_sdk.h"

#include <windows.h>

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

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, HorizonInitThread, nullptr, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        horizon::sdk::GameSdk::Shutdown();
        horizon::DxHook::Shutdown();
        horizon::HookManager::Shutdown();
        horizon::Logger::Shutdown();
    }
    return TRUE;
}
