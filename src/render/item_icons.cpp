#include "render/item_icons.h"

#include "core/logger.h"
#include "render/dx_hook.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace horizon {

namespace {

std::wstring g_texBaseDir;
bool g_baseDirResolved = false;
ComPtr<IWICImagingFactory> g_wicFactory;
bool g_wicInitAttempted = false;
std::unordered_map<std::string, ImTextureID> g_iconCache;

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

void EnsureBaseDir() {
    if (g_baseDirResolved) return;
    g_baseDirResolved = true;

    wchar_t exePath[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(_countof(exePath)));
    if (len == 0 || len >= _countof(exePath)) return;

    std::wstring dir(exePath, len);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dir.resize(slash);

    std::wstring tex = dir + L"\\data\\resource_packs\\vanilla\\textures";
    DWORD attr = GetFileAttributesW(tex.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        g_texBaseDir = tex;
        Logger::Info("ItemIcons: vanilla textures directory resolved");
    } else {
        Logger::Error("ItemIcons: vanilla textures directory not found");
    }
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

// Resolve Bedrock rawId to vanilla texture file path
std::wstring ResolveTexturePath(const std::string& rawId) {
    EnsureBaseDir();
    if (g_texBaseDir.empty() || rawId.empty()) return {};

    // Common Bedrock item/block texture name aliases
    static const std::unordered_map<std::string, const char*> kAliases = {
        {"golden_apple", "items\\apple_golden.png"},
        {"enchanted_golden_apple", "items\\apple_golden.png"},
        {"bow", "items\\bow_standby.png"},
        {"crossbow", "items\\crossbow_standby.png"},
        {"totem_of_undying", "items\\totem.png"},
        {"cooked_beef", "items\\beef_cooked.png"},
        {"steak", "items\\beef_cooked.png"},
        {"beef", "items\\beef_raw.png"},
        {"cooked_porkchop", "items\\porkchop_cooked.png"},
        {"porkchop", "items\\porkchop_raw.png"},
        {"cooked_chicken", "items\\chicken_cooked.png"},
        {"chicken", "items\\chicken_raw.png"},
        {"cooked_mutton", "items\\mutton_cooked.png"},
        {"mutton", "items\\mutton_raw.png"},
        {"water_bucket", "items\\bucket_water.png"},
        {"lava_bucket", "items\\bucket_lava.png"},
        {"milk_bucket", "items\\bucket_milk.png"},
        {"bucket", "items\\bucket_empty.png"},
        {"torch", "blocks\\torch_on.png"},
        {"soul_torch", "blocks\\soul_torch.png"},
        {"redstone_torch", "blocks\\redstone_torch_on.png"},
        {"grass_block", "blocks\\grass_side_carried.png"},
        {"grass", "blocks\\grass_side_carried.png"},
        {"oak_planks", "blocks\\planks_oak.png"},
        {"spruce_planks", "blocks\\planks_spruce.png"},
        {"birch_planks", "blocks\\planks_birch.png"},
        {"jungle_planks", "blocks\\planks_jungle.png"},
        {"acacia_planks", "blocks\\planks_acacia.png"},
        {"dark_oak_planks", "blocks\\planks_big_oak.png"},
        {"oak_log", "blocks\\log_oak.png"},
        {"spruce_log", "blocks\\log_spruce.png"},
        {"birch_log", "blocks\\log_birch.png"},
        {"crafting_table", "blocks\\crafting_table_front.png"},
        {"furnace", "blocks\\furnace_front_off.png"},
        {"chest", "blocks\\chest_front.png"},
        {"tnt", "blocks\\tnt_side.png"},
        {"snowball", "items\\snowball.png"},
        {"ender_pearl", "items\\ender_pearl.png"},
        {"ender_eye", "items\\ender_eye.png"},
        {"flint_and_steel", "items\\flint_and_steel.png"},
        {"wooden_sword", "items\\wood_sword.png"},
        {"wooden_pickaxe", "items\\wood_pickaxe.png"},
        {"wooden_axe", "items\\wood_axe.png"},
        {"wooden_shovel", "items\\wood_shovel.png"},
        {"wooden_hoe", "items\\wood_hoe.png"},
        {"golden_sword", "items\\gold_sword.png"},
        {"golden_pickaxe", "items\\gold_pickaxe.png"},
        {"golden_axe", "items\\gold_axe.png"},
        {"golden_shovel", "items\\gold_shovel.png"},
        {"golden_hoe", "items\\gold_hoe.png"},
        {"golden_helmet", "items\\gold_helmet.png"},
        {"golden_chestplate", "items\\gold_chestplate.png"},
        {"golden_leggings", "items\\gold_leggings.png"},
        {"golden_boots", "items\\gold_boots.png"},
        {"golden_carrot", "items\\carrot_golden.png"},
        {"potion", "items\\potion_bottle_drinkable.png"},
        {"splash_potion", "items\\potion_bottle_splash.png"},
        {"lingering_potion", "items\\potion_bottle_lingering.png"},
        {"experience_bottle", "items\\experience_bottle.png"},
        {"redstone", "items\\redstone_dust.png"},
        {"lapis_lazuli", "items\\dye_powder_blue.png"},
        {"clock", "items\\clock_item.png"},
        {"compass", "items\\compass_item.png"},
    };

    auto it = kAliases.find(rawId);
    if (it != kAliases.end()) {
        std::wstring p = g_texBaseDir + L"\\" + Utf8ToWide(it->second);
        if (FileExistsW(p)) return p;
    }

    std::wstring wName = Utf8ToWide(rawId);
    std::wstring candidates[] = {
        g_texBaseDir + L"\\items\\" + wName + L".png",
        g_texBaseDir + L"\\blocks\\" + wName + L".png",
        g_texBaseDir + L"\\items\\" + wName + L"_0.png",
        g_texBaseDir + L"\\blocks\\" + wName + L"_top.png",
        g_texBaseDir + L"\\blocks\\" + wName + L"_side.png",
    };
    for (const auto& c : candidates) {
        if (FileExistsW(c)) return c;
    }

    // Handle "wooden_*" -> "wood_*", "golden_*" -> "gold_*"
    if (rawId.rfind("wooden_", 0) == 0) {
        std::wstring p = g_texBaseDir + L"\\items\\wood_" + Utf8ToWide(rawId.substr(7)) + L".png";
        if (FileExistsW(p)) return p;
    } else if (rawId.rfind("golden_", 0) == 0) {
        std::wstring p = g_texBaseDir + L"\\items\\gold_" + Utf8ToWide(rawId.substr(7)) + L".png";
        if (FileExistsW(p)) return p;
    }

    return {};
}

ImTextureID LoadPngTexture(const std::wstring& path) {
    if (path.empty() || !EnsureWic()) return nullptr;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(g_wicFactory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
        return nullptr;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) return nullptr;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(g_wicFactory->CreateFormatConverter(&converter)) || !converter) return nullptr;

    if (FAILED(converter->Initialize(
            frame.Get(), GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    UINT srcW = 0, srcH = 0;
    if (FAILED(converter->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0 || srcW > 512 || srcH > 8192) {
        return nullptr;
    }

    std::vector<uint8_t> srcPixels(static_cast<size_t>(srcW) * srcH * 4);
    if (FAILED(converter->CopyPixels(nullptr, srcW * 4, static_cast<UINT>(srcPixels.size()), srcPixels.data()))) {
        return nullptr;
    }

    // Crop top square frame for animated vertical texture strips (e.g. 16x512)
    UINT useH = (srcH > srcW && (srcH % srcW) == 0) ? srcW : srcH;

    // Nearest-neighbor upscale small pixel art (e.g. 16x16 -> 64x64) for crisp rendering under bilinear filtering
    constexpr UINT kTargetSize = 64;
    if (srcW <= 32 && useH <= 32) {
        std::vector<uint8_t> up(kTargetSize * kTargetSize * 4);
        for (UINT y = 0; y < kTargetSize; ++y) {
            UINT sy = (y * useH) / kTargetSize;
            for (UINT x = 0; x < kTargetSize; ++x) {
                UINT sx = (x * srcW) / kTargetSize;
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

} // namespace

ImTextureID ItemIcons::Get(const std::string& rawId) {
    if (rawId.empty()) return nullptr;
    auto it = g_iconCache.find(rawId);
    if (it != g_iconCache.end()) {
        return it->second;
    }

    std::wstring path = ResolveTexturePath(rawId);
    ImTextureID tex = LoadPngTexture(path);
    g_iconCache[rawId] = tex; // Cache negative results too so we never re-hit disk
    return tex;
}

void ItemIcons::Clear() {
    g_iconCache.clear();
    g_wicFactory.Reset();
    g_wicInitAttempted = false;
}

} // namespace horizon
