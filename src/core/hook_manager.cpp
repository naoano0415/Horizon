#include "core/hook_manager.h"
#include "core/logger.h"

#include <MinHook.h>

namespace horizon {

namespace {
bool g_mhInitialized = false;
}

bool HookManager::Initialize() {
    if (g_mhInitialized) return true;
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        Logger::Error("MH_Initialize failed: %d", static_cast<int>(status));
        return false;
    }
    g_mhInitialized = true;
    Logger::Info("MinHook initialized");
    return true;
}

void HookManager::Shutdown() {
    if (!g_mhInitialized) return;
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    g_mhInitialized = false;
    Logger::Info("MinHook shut down");
}

bool HookManager::CreateAndEnable(void* target, void* detour, void** original, const char* name) {
    if (!target || !detour) {
        Logger::Error("Hook %s skipped: null target/detour", name ? name : "unknown");
        return false;
    }
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st != MH_OK && st != MH_ERROR_ALREADY_CREATED) {
        Logger::Error("MH_CreateHook(%s) failed: %d", name ? name : "unknown", static_cast<int>(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK && st != MH_ERROR_ENABLED) {
        Logger::Error("MH_EnableHook(%s) failed: %d", name ? name : "unknown", static_cast<int>(st));
        return false;
    }
    Logger::Info("Hook enabled: %s @ %p", name ? name : "unknown", target);
    return true;
}

} // namespace horizon
