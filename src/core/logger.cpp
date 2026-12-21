#include "core/logger.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>

namespace horizon {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
std::wstring g_logPath;

void WriteFormatted(const char* level, const char* fmt, va_list args) {
    char msg[2048]{};
    vsnprintf(msg, sizeof(msg), fmt, args);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char line[2304]{};
    snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] [%s] %s\n",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level, msg);

    OutputDebugStringA(line);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fputs(line, g_logFile);
        fflush(g_logFile);
    }
}
} // namespace

void Logger::Init() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) return;

    // In UWP AppContainer, GetTempPathW resolves to the package's writable AC\Temp directory.
    wchar_t tempBuf[MAX_PATH * 2]{};
    DWORD len = GetTempPathW(static_cast<DWORD>(_countof(tempBuf)), tempBuf);
    if (len > 0 && len < _countof(tempBuf)) {
        std::wstring dir = std::wstring(tempBuf) + L"Horizon";
        CreateDirectoryW(dir.c_str(), nullptr);
        g_logPath = dir + L"\\horizon.log";
        g_logFile = _wfsopen(g_logPath.c_str(), L"w", _SH_DENYNO);
    }
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Logger::Info(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteFormatted("INFO", fmt, args);
    va_end(args);
}

void Logger::Error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteFormatted("ERROR", fmt, args);
    va_end(args);
}

std::wstring Logger::GetLogPath() {
    return g_logPath;
}

} // namespace horizon
