#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace horizon::sdk {

struct ModuleRange {
    uintptr_t base = 0;
    size_t size = 0;
};

struct MemoryRegion {
    uintptr_t base = 0;
    size_t size = 0;
    uint32_t protect = 0;
};

ModuleRange GetMainModuleRange();
std::vector<MemoryRegion> QueryModuleRegions(const ModuleRange& range);

// Safe read helper using SEH
bool SafeRead(uintptr_t addr, void* outBuf, size_t len);

template <typename T>
bool SafeReadVal(uintptr_t addr, T& outVal) {
    return SafeRead(addr, &outVal, sizeof(T));
}

// Find exact null-terminated ASCII string inside module readable pages
std::vector<uintptr_t> FindAsciiStrings(const ModuleRange& range, const char* needle);

// Find RIP-relative LEA instructions in executable pages referencing targetAddr
std::vector<uintptr_t> FindRipLeaXrefs(const ModuleRange& range, uintptr_t targetAddr);

// Resolve x64 function entry address from an instruction address inside it
uintptr_t FindFunctionStart(uintptr_t instrAddr);

// Find MSVC x64 vtable address for a mangled type name (e.g. ".?AVClientInstance@@")
uintptr_t FindRttiVtable(const ModuleRange& range, const char* mangledName);

// Read MSVC x64 RTTI class name from a polymorphic object pointer (returns "" on failure)
std::string GetRttiClassName(const void* obj);

// Read MSVC x64 std::string safely from memory
bool SafeReadMsvcString(uintptr_t addr, std::string& outStr);

// IDA-style byte pattern scan (e.g. "48 89 5C 24 ? 57") on executable pages
uintptr_t FindPattern(const ModuleRange& range, const char* pattern);

} // namespace horizon::sdk
