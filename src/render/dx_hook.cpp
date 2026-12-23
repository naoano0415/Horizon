#include "render/dx_hook.h"

#include "core/hook_manager.h"
#include "core/logger.h"
#include "input/input_manager.h"
#include "render/item_icons.h"
#include "ui/hud.h"

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace horizon {

namespace {

enum class BackendType {
    None,
    DX11,
    DX12
};

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using CreateSwapChainFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using CreateSwapChainForCoreWindowFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
    IDXGIOutput*, IDXGISwapChain1**);
using CreateSwapChainForCompositionFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
    IDXGIOutput*, IDXGISwapChain1**);

PresentFn g_origPresent = nullptr;
Present1Fn g_origPresent1 = nullptr;
ResizeBuffersFn g_origResizeBuffers = nullptr;
ResizeBuffers1Fn g_origResizeBuffers1 = nullptr;
ExecuteCommandListsFn g_origExecuteCommandLists = nullptr;
CreateSwapChainFn g_origCreateSwapChain = nullptr;
CreateSwapChainForHwndFn g_origCreateSwapChainForHwnd = nullptr;
CreateSwapChainForCoreWindowFn g_origCreateSwapChainForCoreWindow = nullptr;
CreateSwapChainForCompositionFn g_origCreateSwapChainForComposition = nullptr;

std::mutex g_renderMutex;
BackendType g_backend = BackendType::None;
IDXGISwapChain* g_activeSwapChain = nullptr;
ULONGLONG g_lastActivePresentMs = 0;
bool g_imguiCreated = false;
std::atomic<bool> g_shuttingDown{false};

// Re-entrancy and internal DX12 call guards
thread_local int g_presentDepth = 0;
thread_local int g_resizeDepth = 0;
thread_local int g_internalDx12Depth = 0;

struct ScopedInternalDx12 {
    ScopedInternalDx12() { ++g_internalDx12Depth; }
    ~ScopedInternalDx12() { --g_internalDx12Depth; }
};

// Command queue capture state (supports both CreateSwapChain* exact capture and ExecuteCommandLists fallback)
struct ObservedQueue {
    ComPtr<ID3D12CommandQueue> queue;
    uint64_t execCount = 0;
};
std::mutex g_queueCaptureMutex;
std::atomic<bool> g_captureQueuesActive{true};
std::unordered_map<IDXGISwapChain*, ComPtr<ID3D12CommandQueue>> g_swapChainQueueMap;
std::unordered_map<ID3D12Device*, std::vector<ObservedQueue>> g_deviceDirectQueues;

// Frame timing
LARGE_INTEGER g_qpcFreq{};
LARGE_INTEGER g_lastFrameTime{};
float g_smoothedFps = 0.0f;

// DX11 state
ComPtr<ID3D11Device> g_d3d11Device;
ComPtr<ID3D11DeviceContext> g_d3d11Context;
ComPtr<ID3D11RenderTargetView> g_d3d11Rtv;
std::vector<ComPtr<ID3D11ShaderResourceView>> g_dx11DynamicSrvs;
uint32_t g_width = 0;
uint32_t g_height = 0;

// DX12 state
struct Dx12FrameContext {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> renderTarget;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle{};
    UINT64 fenceValue = 0;
};

constexpr UINT kMaxDx12Srvs = 512;
ComPtr<ID3D12Device> g_d3d12Device;
ComPtr<ID3D12CommandQueue> g_d3d12Queue;
ComPtr<ID3D12DescriptorHeap> g_d3d12SrvHeap;
ComPtr<ID3D12DescriptorHeap> g_d3d12RtvHeap;
ComPtr<ID3D12GraphicsCommandList> g_d3d12CmdList;
ComPtr<ID3D12CommandAllocator> g_d3d12UploadAlloc;
ComPtr<ID3D12GraphicsCommandList> g_d3d12UploadList;
ComPtr<ID3D12Fence> g_d3d12Fence;
HANDLE g_d3d12FenceEvent = nullptr;
UINT64 g_d3d12FenceValue = 0;
std::vector<Dx12FrameContext> g_dx12Frames;
std::vector<UINT64> g_dx12ImGuiFrameFences;
size_t g_dx12ImGuiFrameCursor = 0;
std::vector<ComPtr<ID3D12Resource>> g_dx12DynamicTextures;
UINT g_dx12NextSrvSlot = 1; // Slot 0 reserved for ImGui font atlas
bool g_dx12TargetsValid = false;
bool g_dx12ImGuiInitialized = false;
DXGI_FORMAT g_dx12Format = DXGI_FORMAT_R8G8B8A8_UNORM;
DXGI_FORMAT g_dx12ImGuiFormat = DXGI_FORMAT_UNKNOWN;
UINT g_dx12ImGuiBufferCount = 0;
bool g_loggedWaitingForQueue = false;

DXGI_FORMAT NormalizeRenderTargetFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return fmt;
    }
}

float UpdateDeltaAndFps() {
    if (g_qpcFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&g_qpcFreq);
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 1.0f / 60.0f;
    if (g_lastFrameTime.QuadPart != 0) {
        dt = static_cast<float>(now.QuadPart - g_lastFrameTime.QuadPart) /
             static_cast<float>(g_qpcFreq.QuadPart);
        dt = std::clamp(dt, 0.0001f, 0.25f);
        float instantFps = 1.0f / dt;
        g_smoothedFps = (g_smoothedFps <= 0.0f) ? instantFps : (g_smoothedFps * 0.92f + instantFps * 0.08f);
    }
    g_lastFrameTime = now;
    return dt;
}

void EnsureImGuiContext() {
    if (g_imguiCreated) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Avoid writing imgui.ini in UWP read-only working dir
    io.LogFilename = nullptr;
    io.BackendPlatformName = "horizon_uwp";
    Hud::ApplyStyle();
    g_imguiCreated = true;
}

void RecordSwapChainQueue(IDXGISwapChain* swapChain, IUnknown* pDeviceOrQueue) {
    if (!swapChain || !pDeviceOrQueue || g_shuttingDown.load()) return;

    ComPtr<ID3D12CommandQueue> queue;
    if (SUCCEEDED(pDeviceOrQueue->QueryInterface(IID_PPV_ARGS(&queue))) && queue) {
        std::lock_guard<std::mutex> lock(g_queueCaptureMutex);
        g_swapChainQueueMap[swapChain] = queue;
        Logger::Info("Captured DX12 SwapChain (%p) -> CommandQueue (%p) via CreateSwapChain",
                     swapChain, queue.Get());
    }
}

ComPtr<ID3D12CommandQueue> ResolveDx12QueueForSwapChain(IDXGISwapChain* swapChain, ID3D12Device* device) {
    std::lock_guard<std::mutex> lock(g_queueCaptureMutex);

    // 1. Exact queue recorded at CreateSwapChain* time
    auto scIt = g_swapChainQueueMap.find(swapChain);
    if (scIt != g_swapChainQueueMap.end() && scIt->second) {
        ComPtr<ID3D12Device> qDev;
        if (SUCCEEDED(scIt->second->GetDevice(IID_PPV_ARGS(&qDev))) && qDev.Get() == device) {
            return scIt->second;
        }
    }

    // 2. Fallback: most active DIRECT command queue observed for this exact ID3D12Device in ExecuteCommandLists
    auto devIt = g_deviceDirectQueues.find(device);
    if (devIt != g_deviceDirectQueues.end()) {
        ComPtr<ID3D12CommandQueue> bestQueue;
        uint64_t bestCount = 0;
        for (const auto& entry : devIt->second) {
            if (!entry.queue) continue;
            ComPtr<ID3D12Device> qDev;
            if (SUCCEEDED(entry.queue->GetDevice(IID_PPV_ARGS(&qDev))) && qDev.Get() == device) {
                if (!bestQueue || entry.execCount > bestCount) {
                    bestQueue = entry.queue;
                    bestCount = entry.execCount;
                }
            }
        }
        if (bestQueue) {
            return bestQueue;
        }
    }

    return nullptr;
}

void ClearCapturedQueues() {
    std::lock_guard<std::mutex> lock(g_queueCaptureMutex);
    g_swapChainQueueMap.clear();
    g_deviceDirectQueues.clear();
}

bool GetSwapChainDimensions(IDXGISwapChain* swapChain, uint32_t& outW, uint32_t& outH) {
    outW = 0;
    outH = 0;
    if (!swapChain) return false;

    ComPtr<IDXGISwapChain1> sc1;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
        DXGI_SWAP_CHAIN_DESC1 desc1{};
        if (SUCCEEDED(sc1->GetDesc1(&desc1)) && desc1.Width > 0 && desc1.Height > 0) {
            outW = desc1.Width;
            outH = desc1.Height;
            return true;
        }
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(swapChain->GetDesc(&desc)) && desc.BufferDesc.Width > 0 && desc.BufferDesc.Height > 0) {
        outW = desc.BufferDesc.Width;
        outH = desc.BufferDesc.Height;
        return true;
    }
    return false;
}

// ---------- DX11 ----------

bool CreateDx11RenderTarget(IDXGISwapChain* swapChain) {
    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr) || !backBuffer) {
        Logger::Error("DX11 GetBuffer failed: 0x%08X", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_TEXTURE2D_DESC desc{};
    backBuffer->GetDesc(&desc);
    g_width = desc.Width;
    g_height = desc.Height;

    DXGI_FORMAT rtvFmt = NormalizeRenderTargetFormat(desc.Format);
    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = rtvFmt;
    rtvDesc.ViewDimension = (desc.SampleDesc.Count > 1)
        ? D3D11_RTV_DIMENSION_TEXTURE2DMS
        : D3D11_RTV_DIMENSION_TEXTURE2D;

    hr = g_d3d11Device->CreateRenderTargetView(
        backBuffer.Get(),
        (rtvFmt != desc.Format) ? &rtvDesc : nullptr,
        &g_d3d11Rtv);
    if (FAILED(hr)) {
        Logger::Error("DX11 CreateRenderTargetView failed: 0x%08X", static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

void CleanupDx11Resources() {
    ItemIcons::Clear();
    if (g_imguiCreated && g_backend == BackendType::DX11) {
        ImGui_ImplDX11_Shutdown();
    }
    g_dx11DynamicSrvs.clear();
    g_d3d11Rtv.Reset();
    g_d3d11Context.Reset();
    g_d3d11Device.Reset();
}

bool InitDx11(IDXGISwapChain* swapChain, ComPtr<ID3D11Device> device) {
    g_d3d11Device = std::move(device);
    g_d3d11Device->GetImmediateContext(&g_d3d11Context);
    if (!g_d3d11Context) {
        g_d3d11Device.Reset();
        return false;
    }

    if (!CreateDx11RenderTarget(swapChain)) {
        g_d3d11Context.Reset();
        g_d3d11Device.Reset();
        return false;
    }

    EnsureImGuiContext();
    if (!ImGui_ImplDX11_Init(g_d3d11Device.Get(), g_d3d11Context.Get())) {
        Logger::Error("ImGui_ImplDX11_Init failed");
        g_d3d11Rtv.Reset();
        g_d3d11Context.Reset();
        g_d3d11Device.Reset();
        return false;
    }

    g_backend = BackendType::DX11;
    g_activeSwapChain = swapChain;
    g_lastActivePresentMs = GetTickCount64();
    g_captureQueuesActive.store(false, std::memory_order_relaxed);
    ClearCapturedQueues();
    Logger::Info("Initialized DX11 ImGui backend (%ux%u)", g_width, g_height);
    return true;
}

void RenderDx11(IDXGISwapChain* swapChain, float dt) {
    uint32_t curW = 0, curH = 0;
    if (GetSwapChainDimensions(swapChain, curW, curH) &&
        (curW != g_width || curH != g_height)) {
        g_d3d11Rtv.Reset();
    }

    if (!g_d3d11Rtv) {
        if (!CreateDx11RenderTarget(swapChain)) return;
    }
    if (g_width == 0 || g_height == 0) return;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(g_width), static_cast<float>(g_height));
    io.DeltaTime = dt;
    InputManager::OnNewFrame(g_width, g_height);

    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();

    FrameStats stats{};
    stats.backendName = "DX11";
    stats.width = g_width;
    stats.height = g_height;
    stats.fps = g_smoothedFps;
    Hud::UpdateAndRender(stats);

    ImGui::Render();

    ImDrawData* drawData = ImGui::GetDrawData();
    if (!drawData || drawData->CmdListsCount == 0) {
        return;
    }

    // Preserve and restore currently bound render targets so we don't disturb the game's pipeline state
    ComPtr<ID3D11RenderTargetView> prevRtv;
    ComPtr<ID3D11DepthStencilView> prevDsv;
    g_d3d11Context->OMGetRenderTargets(1, &prevRtv, &prevDsv);

    ID3D11RenderTargetView* rtv = g_d3d11Rtv.Get();
    g_d3d11Context->OMSetRenderTargets(1, &rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(drawData);

    ID3D11RenderTargetView* restoreRtv = prevRtv.Get();
    g_d3d11Context->OMSetRenderTargets(1, &restoreRtv, prevDsv.Get());
}

// ---------- DX12 ----------

bool WaitForDx12Fence(UINT64 target, DWORD timeoutMs) {
    if (!g_d3d12Fence || !g_d3d12FenceEvent || target == 0) return true;
    UINT64 completed = g_d3d12Fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        return false; // Device removed
    }
    if (completed < target) {
        if (FAILED(g_d3d12Fence->SetEventOnCompletion(target, g_d3d12FenceEvent))) {
            return false;
        }
        DWORD res = WaitForSingleObject(g_d3d12FenceEvent, timeoutMs);
        return res == WAIT_OBJECT_0;
    }
    return true;
}

void WaitForDx12GpuIdle() {
    if (!g_d3d12Queue || !g_d3d12Fence || !g_d3d12FenceEvent) return;
    UINT64 target = ++g_d3d12FenceValue;
    if (SUCCEEDED(g_d3d12Queue->Signal(g_d3d12Fence.Get(), target))) {
        WaitForDx12Fence(target, 2000);
    }
}

void ReleaseDx12Targets() {
    WaitForDx12GpuIdle();
    for (auto& ctx : g_dx12Frames) {
        ctx.renderTarget.Reset();
        ctx.fenceValue = 0;
    }
    for (auto& fv : g_dx12ImGuiFrameFences) {
        fv = 0;
    }
    g_dx12TargetsValid = false;
}

bool GetSwapChainBufferCount(IDXGISwapChain3* swapChain3, UINT& outCount) {
    outCount = 0;

    // UWP CoreWindow / Composition swap chains reject IDXGISwapChain::GetDesc; always try GetDesc1 first.
    DXGI_SWAP_CHAIN_DESC1 desc1{};
    HRESULT hr1 = swapChain3->GetDesc1(&desc1);
    if (SUCCEEDED(hr1) && desc1.BufferCount > 0) {
        outCount = desc1.BufferCount;
        return true;
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    HRESULT hr = swapChain3->GetDesc(&desc);
    if (SUCCEEDED(hr) && desc.BufferCount > 0) {
        outCount = desc.BufferCount;
        return true;
    }

    Logger::Error("DX12 GetDesc1 (0x%08X) and GetDesc (0x%08X) failed",
                  static_cast<unsigned>(hr1), static_cast<unsigned>(hr));
    return false;
}

bool CreateDx12Targets(IDXGISwapChain3* swapChain3) {
    UINT count = 0;
    if (!GetSwapChainBufferCount(swapChain3, count)) {
        return false;
    }

    if (g_dx12Frames.size() != count || !g_d3d12RtvHeap) {
        g_dx12Frames.clear();
        g_dx12Frames.resize(count);
        g_dx12ImGuiFrameFences.assign(count, 0);
        g_dx12ImGuiFrameCursor = 0;
        g_d3d12RtvHeap.Reset();

        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeapDesc.NumDescriptors = count;
        rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        HRESULT hr = g_d3d12Device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&g_d3d12RtvHeap));
        if (FAILED(hr)) {
            Logger::Error("DX12 CreateDescriptorHeap(RTV) failed: 0x%08X", static_cast<unsigned>(hr));
            return false;
        }

        UINT rtvInc = g_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = g_d3d12RtvHeap->GetCPUDescriptorHandleForHeapStart();

        for (UINT i = 0; i < count; ++i) {
            hr = g_d3d12Device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_dx12Frames[i].allocator));
            if (FAILED(hr)) {
                Logger::Error("DX12 CreateCommandAllocator(%u) failed: 0x%08X", i, static_cast<unsigned>(hr));
                return false;
            }
            g_dx12Frames[i].rtvHandle.ptr = rtvStart.ptr + static_cast<SIZE_T>(i) * rtvInc;
        }
    }

    for (UINT i = 0; i < count; ++i) {
        ComPtr<ID3D12Resource> backBuffer;
        HRESULT hr = swapChain3->GetBuffer(i, IID_PPV_ARGS(&backBuffer));
        if (FAILED(hr) || !backBuffer) {
            Logger::Error("DX12 GetBuffer(%u) failed: 0x%08X", i, static_cast<unsigned>(hr));
            ReleaseDx12Targets();
            return false;
        }

        D3D12_RESOURCE_DESC rdesc = backBuffer->GetDesc();
        DXGI_FORMAT rtvFmt = NormalizeRenderTargetFormat(rdesc.Format);
        if (i == 0) {
            g_width = static_cast<uint32_t>(rdesc.Width);
            g_height = static_cast<uint32_t>(rdesc.Height);
            g_dx12Format = rtvFmt;
        }

        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format = rtvFmt;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        rtvDesc.Texture2D.MipSlice = 0;
        rtvDesc.Texture2D.PlaneSlice = 0;

        g_d3d12Device->CreateRenderTargetView(backBuffer.Get(), &rtvDesc, g_dx12Frames[i].rtvHandle);
        g_dx12Frames[i].renderTarget = std::move(backBuffer);
    }

    g_dx12TargetsValid = true;
    return true;
}

bool EnsureDx12ImGuiBackend() {
    UINT count = static_cast<UINT>(g_dx12Frames.size());
    if (count == 0 || !g_d3d12Device || !g_d3d12SrvHeap) return false;

    if (g_dx12ImGuiInitialized &&
        g_dx12ImGuiFormat == g_dx12Format &&
        g_dx12ImGuiBufferCount == count) {
        return true;
    }

    ScopedInternalDx12 internalGuard;
    if (g_dx12ImGuiInitialized) {
        WaitForDx12GpuIdle();
        ImGui_ImplDX12_Shutdown();
        g_dx12ImGuiInitialized = false;
    }

    EnsureImGuiContext();
    if (!ImGui_ImplDX12_Init(
            g_d3d12Device.Get(),
            static_cast<int>(count),
            g_dx12Format,
            g_d3d12SrvHeap.Get(),
            g_d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart(),
            g_d3d12SrvHeap->GetGPUDescriptorHandleForHeapStart())) {
        Logger::Error("ImGui_ImplDX12_Init failed (buffers=%u, fmt=%d)", count, static_cast<int>(g_dx12Format));
        return false;
    }

    g_dx12ImGuiInitialized = true;
    g_dx12ImGuiFormat = g_dx12Format;
    g_dx12ImGuiBufferCount = count;
    g_dx12ImGuiFrameCursor = 0;
    return true;
}

void CleanupDx12Resources() {
    ScopedInternalDx12 internalGuard;
    ItemIcons::Clear();
    ReleaseDx12Targets();

    if (g_dx12ImGuiInitialized) {
        ImGui_ImplDX12_Shutdown();
        g_dx12ImGuiInitialized = false;
    }
    g_dx12ImGuiFormat = DXGI_FORMAT_UNKNOWN;
    g_dx12ImGuiBufferCount = 0;
    g_dx12ImGuiFrameFences.clear();
    g_dx12ImGuiFrameCursor = 0;

    g_dx12DynamicTextures.clear();
    g_dx12NextSrvSlot = 1;
    g_dx12Frames.clear();
    g_d3d12UploadList.Reset();
    g_d3d12UploadAlloc.Reset();
    g_d3d12CmdList.Reset();
    g_d3d12RtvHeap.Reset();
    g_d3d12SrvHeap.Reset();
    g_d3d12Fence.Reset();
    if (g_d3d12FenceEvent) {
        CloseHandle(g_d3d12FenceEvent);
        g_d3d12FenceEvent = nullptr;
    }
    g_d3d12FenceValue = 0;
    g_d3d12Queue.Reset();
    g_d3d12Device.Reset();
}

bool InitDx12(IDXGISwapChain* swapChain, ComPtr<ID3D12Device> device) {
    ComPtr<ID3D12CommandQueue> queue = ResolveDx12QueueForSwapChain(swapChain, device.Get());
    if (!queue) {
        if (!g_loggedWaitingForQueue) {
            g_loggedWaitingForQueue = true;
            Logger::Info("DX12 swap chain detected (%p, dev=%p); waiting for matching direct command queue...",
                         swapChain, device.Get());
        }
        return false;
    }

    ComPtr<IDXGISwapChain3> swapChain3;
    HRESULT hr = swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3));
    if (FAILED(hr) || !swapChain3) {
        Logger::Error("DX12 QueryInterface(IDXGISwapChain3) failed: 0x%08X", static_cast<unsigned>(hr));
        return false;
    }

    g_d3d12Device = std::move(device);
    g_d3d12Queue = std::move(queue);

    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
    srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.NumDescriptors = kMaxDx12Srvs;
    srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = g_d3d12Device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&g_d3d12SrvHeap));
    if (FAILED(hr)) {
        Logger::Error("DX12 CreateDescriptorHeap(SRV) failed: 0x%08X", static_cast<unsigned>(hr));
        CleanupDx12Resources();
        return false;
    }

    if (!CreateDx12Targets(swapChain3.Get())) {
        CleanupDx12Resources();
        return false;
    }

    hr = g_d3d12Device->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_dx12Frames[0].allocator.Get(),
        nullptr, IID_PPV_ARGS(&g_d3d12CmdList));
    if (FAILED(hr)) {
        Logger::Error("DX12 CreateCommandList failed: 0x%08X", static_cast<unsigned>(hr));
        CleanupDx12Resources();
        return false;
    }
    g_d3d12CmdList->Close();

    if (SUCCEEDED(g_d3d12Device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_d3d12UploadAlloc)))) {
        if (SUCCEEDED(g_d3d12Device->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_d3d12UploadAlloc.Get(),
                nullptr, IID_PPV_ARGS(&g_d3d12UploadList)))) {
            g_d3d12UploadList->Close();
        }
    }

    hr = g_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_d3d12Fence));
    if (FAILED(hr)) {
        Logger::Error("DX12 CreateFence failed: 0x%08X", static_cast<unsigned>(hr));
        CleanupDx12Resources();
        return false;
    }
    g_d3d12FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_d3d12FenceEvent) {
        Logger::Error("DX12 CreateEventW failed");
        CleanupDx12Resources();
        return false;
    }

    if (!EnsureDx12ImGuiBackend()) {
        CleanupDx12Resources();
        return false;
    }

    g_backend = BackendType::DX12;
    g_activeSwapChain = swapChain;
    g_lastActivePresentMs = GetTickCount64();
    g_loggedWaitingForQueue = false;
    g_captureQueuesActive.store(false, std::memory_order_relaxed);
    ClearCapturedQueues();
    Logger::Info("Initialized DX12 ImGui backend (%ux%u, buffers=%zu, fmt=%d, queue=%p)",
                 g_width, g_height, g_dx12Frames.size(), static_cast<int>(g_dx12Format), g_d3d12Queue.Get());
    return true;
}

void ResetBackendForReinit() {
    if (g_backend == BackendType::DX12) {
        CleanupDx12Resources();
    } else if (g_backend == BackendType::DX11) {
        CleanupDx11Resources();
    }
    g_backend = BackendType::None;
    g_activeSwapChain = nullptr;
    g_width = 0;
    g_height = 0;
    g_loggedWaitingForQueue = false;
    g_captureQueuesActive.store(true, std::memory_order_relaxed);
}

void RenderDx12(IDXGISwapChain* swapChain, float dt) {
    if (!g_d3d12Device || !g_d3d12Queue) return;

    if (g_d3d12Device->GetDeviceRemovedReason() != S_OK) {
        Logger::Error("DX12 device removed (0x%08X); resetting backend for re-init",
                      static_cast<unsigned>(g_d3d12Device->GetDeviceRemovedReason()));
        ResetBackendForReinit();
        return;
    }

    ComPtr<IDXGISwapChain3> swapChain3;
    if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3))) || !swapChain3) return;

    uint32_t curW = 0, curH = 0;
    if (g_dx12TargetsValid && GetSwapChainDimensions(swapChain, curW, curH) &&
        (curW != g_width || curH != g_height)) {
        ReleaseDx12Targets();
    }

    if (!g_dx12TargetsValid) {
        if (!CreateDx12Targets(swapChain3.Get())) return;
        if (!EnsureDx12ImGuiBackend()) return;
    }
    if (g_width == 0 || g_height == 0 || g_dx12Frames.empty()) return;

    UINT idx = swapChain3->GetCurrentBackBufferIndex();
    if (idx >= g_dx12Frames.size()) return;

    Dx12FrameContext& ctx = g_dx12Frames[idx];
    if (!ctx.renderTarget || !ctx.allocator) return;

    // Wait for BOTH this backbuffer's allocator and the ImGui vertex/index ring slot
    if (!WaitForDx12Fence(ctx.fenceValue, 1000)) return;
    if (g_dx12ImGuiFrameCursor < g_dx12ImGuiFrameFences.size()) {
        if (!WaitForDx12Fence(g_dx12ImGuiFrameFences[g_dx12ImGuiFrameCursor], 1000)) return;
    }

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(g_width), static_cast<float>(g_height));
    io.DeltaTime = dt;
    InputManager::OnNewFrame(g_width, g_height);

    {
        // ImGui_ImplDX12_NewFrame lazily calls CreateFontsTexture() on a temp queue;
        // guard so DetourExecuteCommandLists ignores it.
        ScopedInternalDx12 internalGuard;
        ImGui_ImplDX12_NewFrame();
    }
    ImGui::NewFrame();

    FrameStats stats{};
    stats.backendName = "DX12";
    stats.width = g_width;
    stats.height = g_height;
    stats.fps = g_smoothedFps;
    Hud::UpdateAndRender(stats);

    ImGui::Render();

    ImDrawData* drawData = ImGui::GetDrawData();
    if (!drawData || drawData->CmdListsCount == 0) {
        return;
    }

    if (FAILED(ctx.allocator->Reset())) return;
    if (FAILED(g_d3d12CmdList->Reset(ctx.allocator.Get(), nullptr))) return;

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = ctx.renderTarget.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_d3d12CmdList->ResourceBarrier(1, &barrier);

    g_d3d12CmdList->OMSetRenderTargets(1, &ctx.rtvHandle, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {g_d3d12SrvHeap.Get()};
    g_d3d12CmdList->SetDescriptorHeaps(1, heaps);

    ImGui_ImplDX12_RenderDrawData(drawData, g_d3d12CmdList.Get());

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_d3d12CmdList->ResourceBarrier(1, &barrier);

    if (FAILED(g_d3d12CmdList->Close())) return;

    {
        ScopedInternalDx12 internalGuard;
        ID3D12CommandList* cmdLists[] = {g_d3d12CmdList.Get()};
        if (g_origExecuteCommandLists) {
            g_origExecuteCommandLists(g_d3d12Queue.Get(), 1, cmdLists);
        } else {
            g_d3d12Queue->ExecuteCommandLists(1, cmdLists);
        }
    }

    if (g_d3d12Fence) {
        UINT64 fv = ++g_d3d12FenceValue;
        if (SUCCEEDED(g_d3d12Queue->Signal(g_d3d12Fence.Get(), fv))) {
            ctx.fenceValue = fv;
            if (g_dx12ImGuiFrameCursor < g_dx12ImGuiFrameFences.size()) {
                g_dx12ImGuiFrameFences[g_dx12ImGuiFrameCursor] = fv;
            }
        }
    }

    if (!g_dx12ImGuiFrameFences.empty()) {
        g_dx12ImGuiFrameCursor = (g_dx12ImGuiFrameCursor + 1) % g_dx12ImGuiFrameFences.size();
    }
}

// ---------- Hook Detours ----------

void OnPresentCommon(IDXGISwapChain* swapChain) {
    if (g_shuttingDown.load() || !swapChain) return;

    std::lock_guard<std::mutex> lock(g_renderMutex);
    float dt = UpdateDeltaAndFps();

    uint32_t scW = 0, scH = 0;
    bool hasDims = GetSwapChainDimensions(swapChain, scW, scH);

    // Ignore tiny auxiliary swap chains (e.g. UWP XAML/WebView sub-surfaces) when picking a backend
    if (g_backend == BackendType::None && hasDims && (scW < 200 || scH < 150)) {
        return;
    }

    // If the previously active swap chain has gone silent, or a significantly larger main swap chain
    // appears (e.g. game transitioned from a small auxiliary surface to the main viewport), re-init.
    if (g_backend != BackendType::None && swapChain != g_activeSwapChain) {
        ULONGLONG now = GetTickCount64();
        uint64_t curArea = static_cast<uint64_t>(g_width) * static_cast<uint64_t>(g_height);
        uint64_t newArea = hasDims ? (static_cast<uint64_t>(scW) * static_cast<uint64_t>(scH)) : 0;
        bool significantlyLarger = hasDims && (scW >= 320 && scH >= 200) && (newArea > curArea + (curArea / 4));
        if ((now - g_lastActivePresentMs > 1500) || significantlyLarger) {
            Logger::Info("Active swap chain changed (%p %ux%u -> %p %ux%u); re-initializing backend",
                         g_activeSwapChain, g_width, g_height, swapChain, scW, scH);
            ResetBackendForReinit();
        } else {
            return;
        }
    }

    if (g_backend == BackendType::None) {
        ComPtr<ID3D12Device> dev12;
        if (SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&dev12))) && dev12) {
            if (!InitDx12(swapChain, std::move(dev12))) {
                return;
            }
        } else {
            ComPtr<ID3D11Device> dev11;
            if (SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&dev11))) && dev11) {
                if (!InitDx11(swapChain, std::move(dev11))) {
                    return;
                }
            } else {
                return;
            }
        }
    }

    if (swapChain != g_activeSwapChain) {
        return;
    }

    g_lastActivePresentMs = GetTickCount64();

    if (g_backend == BackendType::DX12) {
        RenderDx12(swapChain, dt);
    } else if (g_backend == BackendType::DX11) {
        RenderDx11(swapChain, dt);
    }
}

void OnBeforeResizeBuffers(IDXGISwapChain* pSwapChain) {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (pSwapChain != g_activeSwapChain) return;

    if (g_backend == BackendType::DX11) {
        g_d3d11Rtv.Reset();
    } else if (g_backend == BackendType::DX12) {
        ReleaseDx12Targets();
    }
}

HRESULT STDMETHODCALLTYPE DetourPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    bool isTest = (Flags & DXGI_PRESENT_TEST) != 0;
    if (++g_presentDepth == 1 && !isTest) {
        OnPresentCommon(pSwapChain);
    }
    HRESULT hr = g_origPresent(pSwapChain, SyncInterval, Flags);
    --g_presentDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourPresent1(
    IDXGISwapChain1* pSwapChain, UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pParams) {
    bool isTest = (PresentFlags & DXGI_PRESENT_TEST) != 0;
    if (++g_presentDepth == 1 && !isTest) {
        OnPresentCommon(pSwapChain);
    }
    HRESULT hr = g_origPresent1(pSwapChain, SyncInterval, PresentFlags, pParams);
    --g_presentDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourResizeBuffers(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    if (++g_resizeDepth == 1) {
        OnBeforeResizeBuffers(pSwapChain);
    }
    HRESULT hr = g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    --g_resizeDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourResizeBuffers1(
    IDXGISwapChain3* pSwapChain, UINT BufferCount, UINT Width, UINT Height,
    DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue) {
    if (++g_resizeDepth == 1) {
        OnBeforeResizeBuffers(pSwapChain);
    }
    HRESULT hr = g_origResizeBuffers1(
        pSwapChain, BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    --g_resizeDepth;
    return hr;
}

void STDMETHODCALLTYPE DetourExecuteCommandLists(
    ID3D12CommandQueue* pQueue, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists) {
    if (g_captureQueuesActive.load(std::memory_order_relaxed) &&
        g_internalDx12Depth == 0 &&
        pQueue &&
        !g_shuttingDown.load()) {
        D3D12_COMMAND_QUEUE_DESC desc = pQueue->GetDesc();
        if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ComPtr<ID3D12Device> dev;
            if (SUCCEEDED(pQueue->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
                std::lock_guard<std::mutex> lock(g_queueCaptureMutex);
                auto& list = g_deviceDirectQueues[dev.Get()];
                bool found = false;
                for (auto& entry : list) {
                    if (entry.queue.Get() == pQueue) {
                        ++entry.execCount;
                        found = true;
                        break;
                    }
                }
                if (!found && list.size() < 8) {
                    list.push_back({pQueue, 1});
                    Logger::Info("Observed DX12 direct command queue: %p (dev=%p)", pQueue, dev.Get());
                }
            }
        }
    }
    g_origExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
}

HRESULT STDMETHODCALLTYPE DetourCreateSwapChain(
    IDXGIFactory* pFactory, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChain(pFactory, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && g_internalDx12Depth == 0) {
        RecordSwapChainQueue(*ppSwapChain, pDevice);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourCreateSwapChainForHwnd(
    IDXGIFactory2* pFactory, IUnknown* pDevice, HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
    IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChainForHwnd(
        pFactory, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && g_internalDx12Depth == 0) {
        RecordSwapChainQueue(*ppSwapChain, pDevice);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourCreateSwapChainForCoreWindow(
    IDXGIFactory2* pFactory, IUnknown* pDevice, IUnknown* pWindow,
    const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChainForCoreWindow(
        pFactory, pDevice, pWindow, pDesc, pRestrictToOutput, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && g_internalDx12Depth == 0) {
        RecordSwapChainQueue(*ppSwapChain, pDevice);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourCreateSwapChainForComposition(
    IDXGIFactory2* pFactory, IUnknown* pDevice,
    const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChainForComposition(
        pFactory, pDevice, pDesc, pRestrictToOutput, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && g_internalDx12Depth == 0) {
        RecordSwapChainQueue(*ppSwapChain, pDevice);
    }
    return hr;
}

// ---------- Dummy Device / Vtable Discovery ----------

struct DummyWindow {
    WNDCLASSEXW wc{};
    HWND hwnd = nullptr;

    bool Create() {
        wc.cbSize = sizeof(WNDCLASSEXW);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"HorizonDummyDxWindow";
        RegisterClassExW(&wc);
        hwnd = CreateWindowExW(
            0, wc.lpszClassName, L"HorizonDummy", WS_OVERLAPPEDWINDOW,
            0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
        return hwnd != nullptr;
    }

    ~DummyWindow() {
        if (hwnd) DestroyWindow(hwnd);
        if (wc.lpszClassName) UnregisterClassW(wc.lpszClassName, wc.hInstance);
    }
};

struct ResolvedVtables {
    void* present = nullptr;
    void* resizeBuffers = nullptr;
    void* present1 = nullptr;
    void* resizeBuffers1 = nullptr;
    void* execCmdLists = nullptr;
    void* createSc = nullptr;
    void* createScForHwnd = nullptr;
    void* createScForCoreWindow = nullptr;
    void* createScForComposition = nullptr;
};

void CaptureSwapChainVtables(IDXGISwapChain* sc, ResolvedVtables& out) {
    if (!sc) return;
    void** scVtable = *reinterpret_cast<void***>(sc);
    out.present = scVtable[8];        // IDXGISwapChain::Present
    out.resizeBuffers = scVtable[13]; // IDXGISwapChain::ResizeBuffers

    ComPtr<IDXGISwapChain1> sc1;
    if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
        void** sc1Vtable = *reinterpret_cast<void***>(sc1.Get());
        out.present1 = sc1Vtable[22]; // IDXGISwapChain1::Present1
    }

    ComPtr<IDXGISwapChain3> sc3;
    if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3) {
        void** sc3Vtable = *reinterpret_cast<void***>(sc3.Get());
        out.resizeBuffers1 = sc3Vtable[39]; // IDXGISwapChain3::ResizeBuffers1
    }
}

bool ResolveVtables(ResolvedVtables& out) {
    DummyWindow dummy;
    if (!dummy.Create()) {
        Logger::Error("Failed to create dummy window");
        return false;
    }

    ScopedInternalDx12 internalGuard;

    // Resolve IDXGIFactory2 + DX12 CommandQueue + SwapChain3 vtables
    ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
        ComPtr<IDXGIFactory2> factory2;
        if (SUCCEEDED(factory.As(&factory2)) && factory2) {
            void** fVtable = *reinterpret_cast<void***>(factory2.Get());
            out.createSc = fVtable[10];               // IDXGIFactory::CreateSwapChain
            out.createScForHwnd = fVtable[15];        // IDXGIFactory2::CreateSwapChainForHwnd
            out.createScForCoreWindow = fVtable[16];  // IDXGIFactory2::CreateSwapChainForCoreWindow
            out.createScForComposition = fVtable[24]; // IDXGIFactory2::CreateSwapChainForComposition
        }

        ComPtr<ID3D12Device> dev12;
        if (SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12))) && dev12) {
            D3D12_COMMAND_QUEUE_DESC qdesc{};
            qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            ComPtr<ID3D12CommandQueue> queue;
            if (SUCCEEDED(dev12->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue))) && queue) {
                void** qVtable = *reinterpret_cast<void***>(queue.Get());
                out.execCmdLists = qVtable[10]; // ID3D12CommandQueue::ExecuteCommandLists

                DXGI_SWAP_CHAIN_DESC1 scDesc{};
                scDesc.BufferCount = 2;
                scDesc.Width = 100;
                scDesc.Height = 100;
                scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                scDesc.SampleDesc.Count = 1;

                ComPtr<IDXGISwapChain1> swapChain1;
                if (SUCCEEDED(factory->CreateSwapChainForHwnd(
                        queue.Get(), dummy.hwnd, &scDesc, nullptr, nullptr, &swapChain1)) && swapChain1) {
                    CaptureSwapChainVtables(swapChain1.Get(), out);
                    Logger::Info("Resolved vtables via DX12 dummy device");
                    return true;
                }
            }
        }
    }

    // Fallback: DX11 dummy (tries hardware then WARP; keeps execCmdLists & IDXGIFactory2 vtables if already resolved)
    const D3D_DRIVER_TYPE driverTypes[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    const DXGI_SWAP_EFFECT swapEffects[] = {DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_SWAP_EFFECT_DISCARD};
    for (D3D_DRIVER_TYPE dt : driverTypes) {
        for (DXGI_SWAP_EFFECT se : swapEffects) {
            DXGI_SWAP_CHAIN_DESC scDesc{};
            scDesc.BufferCount = (se == DXGI_SWAP_EFFECT_FLIP_DISCARD) ? 2 : 1;
            scDesc.BufferDesc.Width = 100;
            scDesc.BufferDesc.Height = 100;
            scDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scDesc.OutputWindow = dummy.hwnd;
            scDesc.SampleDesc.Count = 1;
            scDesc.Windowed = TRUE;
            scDesc.SwapEffect = se;

            ComPtr<IDXGISwapChain> swapChain;
            ComPtr<ID3D11Device> dev11;
            ComPtr<ID3D11DeviceContext> ctx11;
            D3D_FEATURE_LEVEL fl{};
            if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(
                    nullptr, dt, nullptr, 0, nullptr, 0,
                    D3D11_SDK_VERSION, &scDesc, &swapChain, &dev11, &fl, &ctx11)) && swapChain) {
                CaptureSwapChainVtables(swapChain.Get(), out);
                Logger::Info("Resolved vtables via DX11 dummy device (driver=%d, swapEffect=%d)",
                             static_cast<int>(dt), static_cast<int>(se));
                return true;
            }
        }
    }

    Logger::Error("Failed to resolve DXGI vtables");
    return false;
}

} // namespace

bool DxHook::Initialize() {
    ResolvedVtables vt{};
    if (!ResolveVtables(vt)) {
        return false;
    }

    bool ok = true;
    ok &= HookManager::CreateAndEnable(
        vt.present, reinterpret_cast<void*>(&DetourPresent),
        reinterpret_cast<void**>(&g_origPresent), "IDXGISwapChain::Present");

    ok &= HookManager::CreateAndEnable(
        vt.resizeBuffers, reinterpret_cast<void*>(&DetourResizeBuffers),
        reinterpret_cast<void**>(&g_origResizeBuffers), "IDXGISwapChain::ResizeBuffers");

    if (vt.present1) {
        HookManager::CreateAndEnable(
            vt.present1, reinterpret_cast<void*>(&DetourPresent1),
            reinterpret_cast<void**>(&g_origPresent1), "IDXGISwapChain1::Present1");
    }

    if (vt.resizeBuffers1) {
        HookManager::CreateAndEnable(
            vt.resizeBuffers1, reinterpret_cast<void*>(&DetourResizeBuffers1),
            reinterpret_cast<void**>(&g_origResizeBuffers1), "IDXGISwapChain3::ResizeBuffers1");
    }

    if (vt.execCmdLists) {
        HookManager::CreateAndEnable(
            vt.execCmdLists, reinterpret_cast<void*>(&DetourExecuteCommandLists),
            reinterpret_cast<void**>(&g_origExecuteCommandLists), "ID3D12CommandQueue::ExecuteCommandLists");
    }

    if (vt.createSc) {
        HookManager::CreateAndEnable(
            vt.createSc, reinterpret_cast<void*>(&DetourCreateSwapChain),
            reinterpret_cast<void**>(&g_origCreateSwapChain), "IDXGIFactory::CreateSwapChain");
    }

    if (vt.createScForCoreWindow) {
        HookManager::CreateAndEnable(
            vt.createScForCoreWindow, reinterpret_cast<void*>(&DetourCreateSwapChainForCoreWindow),
            reinterpret_cast<void**>(&g_origCreateSwapChainForCoreWindow), "IDXGIFactory2::CreateSwapChainForCoreWindow");
    }

    if (vt.createScForHwnd) {
        HookManager::CreateAndEnable(
            vt.createScForHwnd, reinterpret_cast<void*>(&DetourCreateSwapChainForHwnd),
            reinterpret_cast<void**>(&g_origCreateSwapChainForHwnd), "IDXGIFactory2::CreateSwapChainForHwnd");
    }

    if (vt.createScForComposition) {
        HookManager::CreateAndEnable(
            vt.createScForComposition, reinterpret_cast<void*>(&DetourCreateSwapChainForComposition),
            reinterpret_cast<void**>(&g_origCreateSwapChainForComposition), "IDXGIFactory2::CreateSwapChainForComposition");
    }

    return ok;
}

void DxHook::Shutdown() {
    g_shuttingDown.store(true);
    g_captureQueuesActive.store(false, std::memory_order_relaxed);
    ClearCapturedQueues();

    std::lock_guard<std::mutex> lock(g_renderMutex);

    if (g_backend == BackendType::DX12) {
        CleanupDx12Resources();
    } else if (g_backend == BackendType::DX11) {
        CleanupDx11Resources();
    } else {
        ItemIcons::Clear();
    }

    InputManager::Shutdown();

    if (g_imguiCreated) {
        ImGui::DestroyContext();
        g_imguiCreated = false;
    }

    g_backend = BackendType::None;
    g_activeSwapChain = nullptr;
}

void* DxHook::CreateTextureFromRgba(const uint8_t* rgba, uint32_t width, uint32_t height) {
    if (!rgba || width == 0 || height == 0 || g_shuttingDown.load()) return nullptr;

    if (g_backend == BackendType::DX11 && g_d3d11Device) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = rgba;
        initData.SysMemPitch = width * 4;

        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(g_d3d11Device->CreateTexture2D(&desc, &initData, &tex)) || !tex) {
            return nullptr;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;

        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(g_d3d11Device->CreateShaderResourceView(tex.Get(), &srvDesc, &srv)) || !srv) {
            return nullptr;
        }
        void* id = reinterpret_cast<void*>(srv.Get());
        g_dx11DynamicSrvs.push_back(std::move(srv));
        return id;
    }

    if (g_backend == BackendType::DX12 && g_d3d12Device && g_d3d12Queue &&
        g_d3d12SrvHeap && g_d3d12UploadAlloc && g_d3d12UploadList) {
        if (g_dx12NextSrvSlot >= kMaxDx12Srvs) return nullptr;

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC texDesc{};
        texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        texDesc.Width = width;
        texDesc.Height = height;
        texDesc.DepthOrArraySize = 1;
        texDesc.MipLevels = 1;
        texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texDesc.SampleDesc.Count = 1;
        texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        ComPtr<ID3D12Resource> tex;
        if (FAILED(g_d3d12Device->CreateCommittedResource(
                &defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tex))) || !tex) {
            return nullptr;
        }

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT numRows = 0;
        UINT64 rowSizeInBytes = 0;
        UINT64 uploadSize = 0;
        g_d3d12Device->GetCopyableFootprints(&texDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &uploadSize);
        if (uploadSize == 0 || footprint.Footprint.RowPitch == 0) {
            return nullptr;
        }

        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC bufDesc{};
        bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufDesc.Width = uploadSize;
        bufDesc.Height = 1;
        bufDesc.DepthOrArraySize = 1;
        bufDesc.MipLevels = 1;
        bufDesc.Format = DXGI_FORMAT_UNKNOWN;
        bufDesc.SampleDesc.Count = 1;
        bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ComPtr<ID3D12Resource> uploadBuf;
        if (FAILED(g_d3d12Device->CreateCommittedResource(
                &uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuf))) || !uploadBuf) {
            return nullptr;
        }

        void* mapped = nullptr;
        D3D12_RANGE readRange{0, 0};
        if (FAILED(uploadBuf->Map(0, &readRange, &mapped)) || !mapped) {
            return nullptr;
        }
        auto* dstBytes = static_cast<uint8_t*>(mapped) + footprint.Offset;
        const size_t copyRowBytes = static_cast<size_t>(width) * 4;
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dstBytes + static_cast<size_t>(y) * footprint.Footprint.RowPitch,
                        rgba + static_cast<size_t>(y) * copyRowBytes,
                        copyRowBytes);
        }
        uploadBuf->Unmap(0, nullptr);

        if (FAILED(g_d3d12UploadAlloc->Reset())) return nullptr;
        if (FAILED(g_d3d12UploadList->Reset(g_d3d12UploadAlloc.Get(), nullptr))) return nullptr;

        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = tex.Get();
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = uploadBuf.Get();
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint = footprint;

        g_d3d12UploadList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = tex.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        g_d3d12UploadList->ResourceBarrier(1, &barrier);

        if (FAILED(g_d3d12UploadList->Close())) return nullptr;

        {
            ScopedInternalDx12 internalGuard;
            ID3D12CommandList* lists[] = {g_d3d12UploadList.Get()};
            if (g_origExecuteCommandLists) {
                g_origExecuteCommandLists(g_d3d12Queue.Get(), 1, lists);
            } else {
                g_d3d12Queue->ExecuteCommandLists(1, lists);
            }
            WaitForDx12GpuIdle();
        }

        UINT slot = g_dx12NextSrvSlot++;
        UINT inc = g_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle = g_d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle = g_d3d12SrvHeap->GetGPUDescriptorHandleForHeapStart();
        cpuHandle.ptr += static_cast<SIZE_T>(slot) * inc;
        gpuHandle.ptr += static_cast<UINT64>(slot) * inc;

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        g_d3d12Device->CreateShaderResourceView(tex.Get(), &srvDesc, cpuHandle);

        g_dx12DynamicTextures.push_back(std::move(tex));
        return reinterpret_cast<void*>(static_cast<uintptr_t>(gpuHandle.ptr));
    }

    return nullptr;
}

} // namespace horizon
