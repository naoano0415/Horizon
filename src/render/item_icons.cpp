#include "render/item_icons.h"

#include "core/logger.h"
#include "render/dx_hook.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace horizon {

namespace {

std::wstring g_packRootDir;  // ...\data\resource_packs\vanilla
std::wstring g_texBaseDir;   // ...\data\resource_packs\vanilla\textures
bool g_indexBuilt = false;

// stem (lowercase, no extension) -> full file path (.png preferred over .tga)
std::unordered_map<std::string, std::wstring> g_itemFiles;
std::unordered_map<std::string, std::wstring> g_blockFiles;
// json key (lowercase) -> relative path like "textures/items/apple"
std::unordered_map<std::string, std::string> g_jsonTexMap;

ComPtr<IWICImagingFactory> g_wicFactory;
bool g_wicInitAttempted = false;
std::unordered_map<std::string, ImTextureID> g_iconCache;
std::unordered_set<std::string> g_missingCache;
int g_loggedMisses = 0;

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string WideToLowerAscii(const std::wstring& ws) {
    std::string out;
    out.reserve(ws.size());
    for (wchar_t c : ws) {
        if (c < 128) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

void IndexDirectory(const std::wstring& dir, std::unordered_map<std::string, std::wstring>& target) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring fname = fd.cFileName;
        size_t dot = fname.rfind(L'.');
        if (dot == std::wstring::npos) continue;
        std::string ext = WideToLowerAscii(fname.substr(dot));
        if (ext != ".png" && ext != ".tga") continue;

        std::string stem = WideToLowerAscii(fname.substr(0, dot));
        std::wstring full = dir + L"\\" + fname;
        auto it = target.find(stem);
        // Prefer .png over .tga if both exist
        if (it == target.end() || ext == ".png") {
            target[stem] = std::move(full);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Minimal fast parser for Bedrock's item_texture.json & terrain_texture.json:
// extracts "key": { "textures": "textures/..." } or first string in array/object
void ParseTextureJson(const std::wstring& jsonPath) {
    std::ifstream in(jsonPath, std::ios::binary);
    if (!in.is_open()) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();

    size_t tdPos = text.find("\"texture_data\"");
    if (tdPos == std::string::npos) return;
    size_t brace = text.find('{', tdPos);
    if (brace == std::string::npos) return;

    auto readQuoted = [&](size_t& p, std::string& out) -> bool {
        if (p >= text.size() || text[p] != '"') return false;
        ++p;
        out.clear();
        while (p < text.size()) {
            char c = text[p++];
            if (c == '\\' && p < text.size()) {
                out.push_back(text[p++]);
                continue;
            }
            if (c == '"') return true;
            out.push_back(c);
        }
        return false;
    };

    size_t p = brace + 1;
    int depth = 1;
    std::string curKey;
    bool expectingTexPath = false;

    while (p < text.size() && depth > 0) {
        char c = text[p];
        if (c == '{') {
            ++depth;
            ++p;
        } else if (c == '}') {
            --depth;
            if (depth == 1) {
                curKey.clear();
                expectingTexPath = false;
            }
            ++p;
        } else if (c == '"') {
            std::string tok;
            if (!readQuoted(p, tok)) break;
            if (depth == 1) {
                curKey = ToLowerAscii(tok);
                expectingTexPath = false;
            } else if (!curKey.empty()) {
                if (tok == "textures" || tok == "path") {
                    expectingTexPath = true;
                } else if (expectingTexPath && tok.rfind("textures/", 0) == 0) {
                    if (g_jsonTexMap.find(curKey) == g_jsonTexMap.end()) {
                        g_jsonTexMap[curKey] = tok;
                    }
                    expectingTexPath = false;
                }
            }
        } else {
            ++p;
        }
    }
}

void EnsureTextureIndex() {
    if (g_indexBuilt) return;
    g_indexBuilt = true;

    wchar_t exePath[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(_countof(exePath)));
    if (len == 0 || len >= _countof(exePath)) return;

    std::wstring dir(exePath, len);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dir.resize(slash);

    g_packRootDir = dir + L"\\data\\resource_packs\\vanilla";
    g_texBaseDir = g_packRootDir + L"\\textures";
    DWORD attr = GetFileAttributesW(g_texBaseDir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        Logger::Error("ItemIcons: vanilla textures directory not found");
        return;
    }

    IndexDirectory(g_texBaseDir + L"\\items", g_itemFiles);
    IndexDirectory(g_texBaseDir + L"\\item", g_itemFiles);
    IndexDirectory(g_texBaseDir + L"\\blocks", g_blockFiles);
    ParseTextureJson(g_texBaseDir + L"\\item_texture.json");
    ParseTextureJson(g_texBaseDir + L"\\terrain_texture.json");

    Logger::Info("ItemIcons: indexed %zu item files, %zu block files, %zu json entries",
                 g_itemFiles.size(), g_blockFiles.size(), g_jsonTexMap.size());
}

bool EnsureWic() {
    if (g_wicFactory) return true;
    if (g_wicInitAttempted) return false;
    g_wicInitAttempted = true;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&g_wicFactory));
    if (FAILED(hr) || !g_wicFactory) {
        Logger::Error("ItemIcons: WIC factory creation failed (0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

std::wstring ResolveRelativeTexPath(const std::string& relNoExt) {
    if (relNoExt.empty() || g_packRootDir.empty()) return {};
    std::string s = relNoExt;
    for (char& c : s) {
        if (c == '/') c = '\\';
    }
    std::wstring base = g_packRootDir + L"\\" + Utf8ToWide(s);
    if (FileExistsW(base + L".png")) return base + L".png";
    if (FileExistsW(base + L".tga")) return base + L".tga";
    if (FileExistsW(base)) return base;
    return {};
}

std::wstring LookupStem(const std::string& stem) {
    auto it = g_itemFiles.find(stem);
    if (it != g_itemFiles.end()) return it->second;
    auto bt = g_blockFiles.find(stem);
    if (bt != g_blockFiles.end()) return bt->second;
    auto jt = g_jsonTexMap.find(stem);
    if (jt != g_jsonTexMap.end()) {
        std::wstring p = ResolveRelativeTexPath(jt->second);
        if (!p.empty()) return p;
    }
    return {};
}

std::wstring ResolveTexturePath(const std::string& rawIdIn) {
    EnsureTextureIndex();
    if (g_texBaseDir.empty() || rawIdIn.empty()) return {};

    std::string id = ToLowerAscii(rawIdIn);
    if (id.rfind("minecraft:", 0) == 0) {
        id = id.substr(10);
    }

    static const std::unordered_map<std::string, const char*> kAliases = {
        {"golden_apple", "apple_golden"},
        {"enchanted_golden_apple", "apple_golden"},
        {"bow", "bow_standby"},
        {"crossbow", "crossbow_standby"},
        {"totem_of_undying", "totem"},
        {"water_bucket", "bucket_water"},
        {"lava_bucket", "bucket_lava"},
        {"milk_bucket", "bucket_milk"},
        {"bucket", "bucket_empty"},
        {"torch", "torch_on"},
        {"redstone_torch", "redstone_torch_on"},
        {"grass_block", "grass_side_carried"},
        {"grass", "grass_side_carried"},
        {"crafting_table", "crafting_table_front"},
        {"furnace", "furnace_front_off"},
        {"chest", "chest_front"},
        {"tnt", "tnt_side"},
        {"redstone", "redstone_dust"},
        {"lapis_lazuli", "dye_powder_blue"},
        {"clock", "clock_item"},
        {"compass", "compass_item"},
        {"stone_bricks", "stonebrick"},
        {"oak_wood", "log_oak"},
        {"cobblestone_wall", "cobblestone"},
        {"steak", "beef_cooked"},
        {"cooked_beef", "beef_cooked"},
        {"beef", "beef_raw"},
    };

    if (auto a = kAliases.find(id); a != kAliases.end()) {
        if (auto p = LookupStem(a->second); !p.empty()) return p;
    }

    if (auto p = LookupStem(id); !p.empty()) return p;

    // Common suffixes in vanilla/textures/blocks & items
    const char* suffixes[] = {"_carried", "_top", "_side", "_front", "_0", "_item", "_normal"};
    for (const char* suf : suffixes) {
        if (auto p = LookupStem(id + suf); !p.empty()) return p;
    }

    // Prefix/suffix rewrites matching Bedrock asset naming
    auto tryRewrite = [&](const std::string& cand) -> std::wstring {
        if (auto p = LookupStem(cand); !p.empty()) return p;
        return {};
    };

    if (id.rfind("wooden_", 0) == 0) {
        if (auto p = tryRewrite("wood_" + id.substr(7)); !p.empty()) return p;
    }
    if (id.rfind("golden_", 0) == 0) {
        if (auto p = tryRewrite("gold_" + id.substr(7)); !p.empty()) return p;
    }
    if (id.rfind("cooked_", 0) == 0) {
        if (auto p = tryRewrite(id.substr(7) + "_cooked"); !p.empty()) return p;
    }
    if (id.size() > 7 && id.compare(id.size() - 7, 7, "_planks") == 0) {
        if (auto p = tryRewrite("planks_" + id.substr(0, id.size() - 7)); !p.empty()) return p;
    }
    if (id.size() > 4 && id.compare(id.size() - 4, 4, "_log") == 0) {
        if (auto p = tryRewrite("log_" + id.substr(0, id.size() - 4)); !p.empty()) return p;
    }
    if (id.size() > 5 && id.compare(id.size() - 5, 5, "_wool") == 0) {
        if (auto p = tryRewrite("wool_colored_" + id.substr(0, id.size() - 5)); !p.empty()) return p;
    }
    if (id.size() > 7 && id.compare(id.size() - 7, 7, "_carpet") == 0) {
        if (auto p = tryRewrite("wool_colored_" + id.substr(0, id.size() - 7)); !p.empty()) return p;
    }
    if (id.size() > 9 && id.compare(id.size() - 9, 9, "_concrete") == 0) {
        if (auto p = tryRewrite("concrete_" + id.substr(0, id.size() - 9)); !p.empty()) return p;
    }
    if (id.size() > 4 && id.compare(id.size() - 4, 4, "_bed") == 0) {
        if (auto p = tryRewrite("bed_" + id.substr(0, id.size() - 4)); !p.empty()) return p;
    }
    if (id.size() > 14 && id.compare(id.size() - 14, 14, "_stained_glass") == 0) {
        if (auto p = tryRewrite("glass_" + id.substr(0, id.size() - 14)); !p.empty()) return p;
    }
    if (id.size() > 7 && id.compare(id.size() - 7, 7, "_leaves") == 0) {
        if (auto p = tryRewrite("leaves_" + id.substr(0, id.size() - 7) + "_carried"); !p.empty()) return p;
        if (auto p = tryRewrite("leaves_" + id.substr(0, id.size() - 7)); !p.empty()) return p;
    }
    if (id.size() > 8 && id.compare(id.size() - 8, 8, "_sapling") == 0) {
        if (auto p = tryRewrite("sapling_" + id.substr(0, id.size() - 8)); !p.empty()) return p;
    }
    if (id.size() > 5 && id.compare(id.size() - 5, 5, "_door") == 0) {
        if (auto p = tryRewrite("door_" + id.substr(0, id.size() - 5)); !p.empty()) return p;
    }
    if (id.size() > 4 && id.compare(id.size() - 4, 4, "_dye") == 0) {
        if (auto p = tryRewrite("dye_powder_" + id.substr(0, id.size() - 4)); !p.empty()) return p;
    }

    return {};
}

// Decode 24/32-bit uncompressed (type 2) or RLE (type 10) TGA into RGBA8
bool DecodeTgaRgba(const std::wstring& path, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < 18) return false;

    uint8_t idLen = data[0];
    uint8_t colorMapType = data[1];
    uint8_t imgType = data[2];
    uint16_t w = static_cast<uint16_t>(data[12] | (data[13] << 8));
    uint16_t h = static_cast<uint16_t>(data[14] | (data[15] << 8));
    uint8_t bpp = data[16];
    uint8_t desc = data[17];

    if (colorMapType != 0 || (imgType != 2 && imgType != 10)) return false;
    if (w == 0 || h == 0 || w > 512 || h > 8192) return false;
    if (bpp != 24 && bpp != 32) return false;

    size_t bytesPerPx = bpp / 8;
    size_t pos = 18 + idLen;
    if (pos >= data.size()) return false;

    size_t totalPx = static_cast<size_t>(w) * h;
    std::vector<uint8_t> tmp(totalPx * 4);

    if (imgType == 2) {
        if (pos + totalPx * bytesPerPx > data.size()) return false;
        for (size_t i = 0; i < totalPx; ++i) {
            const uint8_t* p = &data[pos + i * bytesPerPx];
            tmp[i * 4 + 0] = p[2];
            tmp[i * 4 + 1] = p[1];
            tmp[i * 4 + 2] = p[0];
            tmp[i * 4 + 3] = (bytesPerPx == 4) ? p[3] : 255;
        }
    } else {
        size_t px = 0;
        while (px < totalPx && pos < data.size()) {
            uint8_t hdr = data[pos++];
            size_t cnt = (hdr & 0x7F) + 1;
            if (hdr & 0x80) {
                if (pos + bytesPerPx > data.size()) return false;
                uint8_t b = data[pos], g = data[pos + 1], r = data[pos + 2];
                uint8_t a = (bytesPerPx == 4) ? data[pos + 3] : 255;
                pos += bytesPerPx;
                for (size_t k = 0; k < cnt && px < totalPx; ++k, ++px) {
                    tmp[px * 4 + 0] = r;
                    tmp[px * 4 + 1] = g;
                    tmp[px * 4 + 2] = b;
                    tmp[px * 4 + 3] = a;
                }
            } else {
                if (pos + cnt * bytesPerPx > data.size()) return false;
                for (size_t k = 0; k < cnt && px < totalPx; ++k, ++px) {
                    const uint8_t* p = &data[pos];
                    pos += bytesPerPx;
                    tmp[px * 4 + 0] = p[2];
                    tmp[px * 4 + 1] = p[1];
                    tmp[px * 4 + 2] = p[0];
                    tmp[px * 4 + 3] = (bytesPerPx == 4) ? p[3] : 255;
                }
            }
        }
    }

    bool topOrigin = (desc & 0x20) != 0;
    outRgba.resize(totalPx * 4);
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t srcY = topOrigin ? y : (h - 1 - y);
        std::memcpy(&outRgba[static_cast<size_t>(y) * w * 4],
                    &tmp[static_cast<size_t>(srcY) * w * 4],
                    static_cast<size_t>(w) * 4);
    }
    outW = w;
    outH = h;
    return true;
}

bool DecodePngRgba(const std::wstring& path, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) {
    if (!EnsureWic()) return false;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(g_wicFactory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) return false;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(g_wicFactory->CreateFormatConverter(&converter)) || !converter) return false;

    if (FAILED(converter->Initialize(
            frame.Get(), GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    UINT srcW = 0, srcH = 0;
    if (FAILED(converter->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0 || srcW > 512 || srcH > 8192) {
        return false;
    }

    outRgba.resize(static_cast<size_t>(srcW) * srcH * 4);
    if (FAILED(converter->CopyPixels(nullptr, srcW * 4, static_cast<UINT>(outRgba.size()), outRgba.data()))) {
        return false;
    }
    outW = srcW;
    outH = srcH;
    return true;
}

ImTextureID UploadIconPixels(const std::vector<uint8_t>& srcPixels, uint32_t srcW, uint32_t srcH) {
    // Crop top square frame for animated vertical strips (e.g. 16x512)
    uint32_t useH = (srcH > srcW && (srcH % srcW) == 0) ? srcW : srcH;

    // Nearest-neighbor upscale small pixel art (16x16 -> 64x64) for crisp edges
    constexpr uint32_t kTargetSize = 64;
    if (srcW <= 32 && useH <= 32) {
        std::vector<uint8_t> up(kTargetSize * kTargetSize * 4);
        for (uint32_t y = 0; y < kTargetSize; ++y) {
            uint32_t sy = (y * useH) / kTargetSize;
            for (uint32_t x = 0; x < kTargetSize; ++x) {
                uint32_t sx = (x * srcW) / kTargetSize;
                const uint8_t* sp = &srcPixels[(static_cast<size_t>(sy) * srcW + sx) * 4];
                uint8_t* dp = &up[(static_cast<size_t>(y) * kTargetSize + x) * 4];
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = sp[3];
            }
        }
        return static_cast<ImTextureID>(DxHook::CreateTextureFromRgba(up.data(), kTargetSize, kTargetSize));
    }

    return static_cast<ImTextureID>(DxHook::CreateTextureFromRgba(srcPixels.data(), srcW, useH));
}

ImTextureID LoadImageTexture(const std::wstring& path) {
    if (path.empty()) return nullptr;
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    bool ok = false;
    if (path.size() >= 4 && WideToLowerAscii(path.substr(path.size() - 4)) == ".tga") {
        ok = DecodeTgaRgba(path, rgba, w, h);
    } else {
        ok = DecodePngRgba(path, rgba, w, h);
    }
    if (!ok) return nullptr;
    return UploadIconPixels(rgba, w, h);
}

} // namespace

ImTextureID ItemIcons::Get(const std::string& rawId) {
    if (rawId.empty()) return nullptr;
    if (auto it = g_iconCache.find(rawId); it != g_iconCache.end()) {
        return it->second;
    }
    if (g_missingCache.find(rawId) != g_missingCache.end()) {
        return nullptr;
    }

    std::wstring path = ResolveTexturePath(rawId);
    if (path.empty()) {
        g_missingCache.insert(rawId);
        if (g_loggedMisses < 12) {
            ++g_loggedMisses;
            Logger::Info("ItemIcons: no texture found for rawId='%s'", rawId.c_str());
        }
        return nullptr;
    }

    ImTextureID tex = LoadImageTexture(path);
    if (tex) {
        g_iconCache[rawId] = tex;
    }
    return tex;
}

void ItemIcons::Clear() {
    g_iconCache.clear();
    g_missingCache.clear();
    g_wicFactory.Reset();
    g_wicInitAttempted = false;
}

} // namespace horizon
