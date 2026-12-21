#pragma once

#include <string>

namespace horizon {

class Logger {
public:
    static void Init();
    static void Shutdown();
    static void Info(const char* fmt, ...);
    static void Error(const char* fmt, ...);
    static std::wstring GetLogPath();
};

} // namespace horizon
