#pragma once

#include <string>

namespace horizon {

class Config {
public:
    static bool Load();
    static bool Save();
    static std::wstring GetConfigPath();
};

} // namespace horizon
