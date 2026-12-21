#pragma once

namespace horizon {

class HookManager {
public:
    static bool Initialize();
    static void Shutdown();
    static bool CreateAndEnable(void* target, void* detour, void** original, const char* name);
};

} // namespace horizon
