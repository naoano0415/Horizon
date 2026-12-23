#include "sdk/memory.h"

#include <windows.h>

#include <cstring>

namespace horizon::sdk {

namespace {

bool IsReadableProtect(DWORD prot) {
    if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    DWORD base = prot & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
           base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool IsExecutableProtect(DWORD prot) {
    if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    DWORD base = prot & 0xFF;
    return base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool SafeMemcpySeh(void* dst, const void* src, size_t len) {
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

ModuleRange GetMainModuleRange() {
    ModuleRange r{};
    HMODULE hMod = GetModuleHandleW(nullptr);
    if (!hMod) return r;

    r.base = reinterpret_cast<uintptr_t>(hMod);
    IMAGE_DOS_HEADER dos{};
    if (!SafeRead(r.base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return r;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (!SafeRead(r.base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        return r;
    }
    r.size = nt.OptionalHeader.SizeOfImage;
    return r;
}

std::vector<MemoryRegion> QueryModuleRegions(const ModuleRange& range) {
    std::vector<MemoryRegion> regions;
    if (!range.base || !range.size) return regions;

    uintptr_t cur = range.base;
    uintptr_t end = range.base + range.size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        uintptr_t regStart = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        uintptr_t regEnd = regStart + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && IsReadableProtect(mbi.Protect)) {
            uintptr_t clampedStart = regStart < range.base ? range.base : regStart;
            uintptr_t clampedEnd = regEnd > end ? end : regEnd;
            if (clampedEnd > clampedStart) {
                regions.push_back({clampedStart, clampedEnd - clampedStart, mbi.Protect});
            }
        }
        if (regEnd <= cur) break;
        cur = regEnd;
    }
    return regions;
}

bool SafeRead(uintptr_t addr, void* outBuf, size_t len) {
    if (!addr || !outBuf || len == 0) return false;
    if (addr < 0x10000) return false;
    return SafeMemcpySeh(outBuf, reinterpret_cast<const void*>(addr), len);
}

std::vector<uintptr_t> FindAsciiStrings(const ModuleRange& range, const char* needle) {
    std::vector<uintptr_t> results;
    if (!needle) return results;
    size_t needleLen = std::strlen(needle);
    if (needleLen == 0) return results;

    const unsigned char firstByte = static_cast<unsigned char>(needle[0]);
    auto regions = QueryModuleRegions(range);
    for (const auto& reg : regions) {
        if (reg.size <= needleLen + 1) continue;
        const auto* data = reinterpret_cast<const uint8_t*>(reg.base);
        size_t limit = reg.size - needleLen - 1;
        size_t pos = 0;
        while (pos <= limit) {
            const void* hit = std::memchr(data + pos, firstByte, (limit - pos) + 1);
            if (!hit) break;
            size_t idx = static_cast<size_t>(static_cast<const uint8_t*>(hit) - data);
            if (data[idx + needleLen] == 0 && std::memcmp(data + idx, needle, needleLen) == 0) {
                // Allow both standalone and MSVC tail-merged strings (e.g. "hud_screen" inside "hud.hud_screen")
                results.push_back(reg.base + idx);
            }
            pos = idx + 1;
        }
    }
    return results;
}

std::vector<uintptr_t> FindRipLeaXrefs(const ModuleRange& range, uintptr_t targetAddr) {
    std::vector<uintptr_t> xrefs;
    if (!targetAddr) return xrefs;

    auto regions = QueryModuleRegions(range);
    for (const auto& reg : regions) {
        if (!IsExecutableProtect(reg.protect) || reg.size < 7) continue;
        const auto* code = reinterpret_cast<const uint8_t*>(reg.base);
        size_t limit = reg.size - 6; // position of 0x8D byte (must have 1 byte before and 5 bytes after)
        size_t pos = 1;
        while (pos <= limit) {
            const void* hit = std::memchr(code + pos, 0x8D, (limit - pos) + 1);
            if (!hit) break;
            size_t leaIdx = static_cast<size_t>(static_cast<const uint8_t*>(hit) - code);
            size_t i = leaIdx - 1;
            uint8_t rex = code[i];
            if ((rex == 0x48 || rex == 0x4C) && ((code[i + 2] & 0xC7) == 0x05)) {
                int32_t disp = 0;
                std::memcpy(&disp, code + i + 3, sizeof(disp));
                uintptr_t resolved = reg.base + i + 7 + static_cast<intptr_t>(disp);
                if (resolved == targetAddr) {
                    xrefs.push_back(reg.base + i);
                }
            }
            pos = leaIdx + 1;
        }
    }
    return xrefs;
}

uintptr_t FindFunctionStart(uintptr_t instrAddr) {
    if (!instrAddr) return 0;

    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(static_cast<DWORD64>(instrAddr), &imageBase, nullptr);
    if (rf && imageBase) {
        return static_cast<uintptr_t>(imageBase + rf->BeginAddress);
    }

    // Fallback: walk backwards up to 4KB looking for CC CC padding before a standard x64 prologue
    const uint8_t* p = reinterpret_cast<const uint8_t*>(instrAddr);
    for (size_t back = 1; back < 4096; ++back) {
        uintptr_t cand = instrAddr - back;
        uint8_t prev[2]{};
        uint8_t cur[4]{};
        if (!SafeRead(cand - 2, prev, 2) || !SafeRead(cand, cur, 4)) break;
        if (prev[0] == 0xCC && prev[1] == 0xCC) {
            if (cur[0] == 0x48 || cur[0] == 0x40 || cur[0] == 0x55 || cur[0] == 0x53 || cur[0] == 0x56 || cur[0] == 0x57) {
                return cand;
            }
        }
        (void)p;
    }
    return 0;
}

uintptr_t FindRttiVtable(const ModuleRange& range, const char* mangledName) {
    if (!mangledName || !range.base) return 0;

    // Step 1: Locate TypeDescriptor::name (at offset +0x10 inside TypeDescriptor)
    auto strMatches = FindAsciiStrings(range, mangledName);
    if (strMatches.empty()) return 0;

    auto regions = QueryModuleRegions(range);

    for (uintptr_t nameAddr : strMatches) {
        if (nameAddr < range.base + 0x10) continue;
        uintptr_t typeDescAddr = nameAddr - 0x10;
        uint32_t typeDescRva = static_cast<uint32_t>(typeDescAddr - range.base);

        // Step 2: Locate RTTICompleteObjectLocator (signature==1, offset==0, pTypeDescriptor==typeDescRva)
        // Note: Under Themida, unpacked .rdata/.data pages may be RWX, so scan all readable regions.
        std::vector<uintptr_t> locators;
        for (const auto& reg : regions) {
            if (reg.size < 24) continue;
            const auto* bytes = reinterpret_cast<const uint8_t*>(reg.base);
            for (size_t i = 0; i + 24 <= reg.size; i += 4) {
                uint32_t sig = 0, offset = 0, tdRva = 0, selfRva = 0;
                std::memcpy(&sig, bytes + i, 4);
                if (sig != 1) continue;
                std::memcpy(&offset, bytes + i + 4, 4);
                if (offset != 0) continue; // primary vtable only
                std::memcpy(&tdRva, bytes + i + 12, 4);
                if (tdRva != typeDescRva) continue;
                std::memcpy(&selfRva, bytes + i + 20, 4);
                if (selfRva == static_cast<uint32_t>((reg.base + i) - range.base)) {
                    locators.push_back(reg.base + i);
                }
            }
        }

        // Step 3: Locate vtable[-1] pointing to the locator
        for (uintptr_t locAddr : locators) {
            for (const auto& reg : regions) {
                if (reg.size < 16) continue;
                const auto* ptrs = reinterpret_cast<const uintptr_t*>(reg.base);
                size_t count = reg.size / sizeof(uintptr_t);
                for (size_t i = 0; i + 1 < count; ++i) {
                    if (ptrs[i] == locAddr) {
                        uintptr_t vtableAddr = reg.base + (i + 1) * sizeof(uintptr_t);
                        uintptr_t firstFn = ptrs[i + 1];
                        if (firstFn >= range.base && firstFn < range.base + range.size) {
                            return vtableAddr;
                        }
                    }
                }
            }
        }
    }

    return 0;
}

std::string GetRttiClassName(const void* obj) {
    if (!obj) return {};
    uintptr_t vtable = 0;
    if (!SafeReadVal(reinterpret_cast<uintptr_t>(obj), vtable) || vtable < 0x10000) return {};

    uintptr_t colAddr = 0;
    if (!SafeReadVal(vtable - sizeof(uintptr_t), colAddr) || colAddr < 0x10000) return {};

    struct ColHeader {
        uint32_t signature;
        uint32_t offset;
        uint32_t cdOffset;
        uint32_t pTypeDescriptor;
        uint32_t pClassDescriptor;
        uint32_t pSelf;
    } col{};
    if (!SafeReadVal(colAddr, col)) return {};
    if (col.signature != 1 || col.pSelf == 0) return {};

    uintptr_t moduleBase = colAddr - col.pSelf;
    uintptr_t typeDescAddr = moduleBase + col.pTypeDescriptor;

    char nameBuf[128]{};
    if (!SafeRead(typeDescAddr + 0x10, nameBuf, sizeof(nameBuf) - 1)) return {};
    nameBuf[sizeof(nameBuf) - 1] = '\0';

    // Expect ".?AVClassName@@" or ".?AUClassName@@"
    if (std::strncmp(nameBuf, ".?AV", 4) != 0 && std::strncmp(nameBuf, ".?AU", 4) != 0) {
        return {};
    }
    const char* end = std::strstr(nameBuf + 4, "@@");
    if (!end) return {};
    return std::string(nameBuf + 4, static_cast<size_t>(end - (nameBuf + 4)));
}

bool SafeReadMsvcString(uintptr_t addr, std::string& outStr) {
    if (!addr || addr < 0x10000) return false;
    struct RawMsvcString {
        union {
            char buf[16];
            uintptr_t ptr;
        };
        uint64_t size;
        uint64_t capacity;
    } raw{};

    if (!SafeReadVal(addr, raw)) return false;
    if (raw.size == 0 || raw.size > 128 || raw.capacity < raw.size || raw.capacity > 4096) {
        return false;
    }

    char tmp[130]{};
    if (raw.capacity >= 16) {
        if (!SafeRead(raw.ptr, tmp, static_cast<size_t>(raw.size))) return false;
    } else {
        std::memcpy(tmp, raw.buf, static_cast<size_t>(raw.size));
    }
    tmp[raw.size] = '\0';

    // Verify printable ASCII
    for (uint64_t i = 0; i < raw.size; ++i) {
        unsigned char c = static_cast<unsigned char>(tmp[i]);
        if (c < 0x20 || c > 0x7E) return false;
    }
    outStr.assign(tmp, static_cast<size_t>(raw.size));
    return true;
}

uintptr_t FindPattern(const ModuleRange& range, const char* pattern) {
    if (!pattern) return 0;

    std::vector<int> bytes;
    const char* p = pattern;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (*p == '?') {
            bytes.push_back(-1);
            while (*p == '?') ++p;
        } else {
            char* end = nullptr;
            long val = std::strtol(p, &end, 16);
            if (end == p) break;
            bytes.push_back(static_cast<int>(val & 0xFF));
            p = end;
        }
    }
    if (bytes.empty()) return 0;

    auto regions = QueryModuleRegions(range);
    size_t patLen = bytes.size();
    size_t anchorOffset = 0;
    while (anchorOffset < patLen && bytes[anchorOffset] == -1) {
        ++anchorOffset;
    }

    for (const auto& reg : regions) {
        if (!IsExecutableProtect(reg.protect) || reg.size < patLen) continue;
        const auto* data = reinterpret_cast<const uint8_t*>(reg.base);
        size_t limit = reg.size - patLen;
        if (anchorOffset < patLen) {
            int anchorByte = bytes[anchorOffset];
            size_t pos = anchorOffset;
            size_t maxAnchor = limit + anchorOffset;
            while (pos <= maxAnchor) {
                const void* hit = std::memchr(data + pos, anchorByte, (maxAnchor - pos) + 1);
                if (!hit) break;
                size_t hitIdx = static_cast<size_t>(static_cast<const uint8_t*>(hit) - data);
                size_t startIdx = hitIdx - anchorOffset;
                bool match = true;
                for (size_t j = 0; j < patLen; ++j) {
                    if (bytes[j] != -1 && data[startIdx + j] != static_cast<uint8_t>(bytes[j])) {
                        match = false;
                        break;
                    }
                }
                if (match) return reg.base + startIdx;
                pos = hitIdx + 1;
            }
        } else {
            return reg.base;
        }
    }
    return 0;
}

} // namespace horizon::sdk
