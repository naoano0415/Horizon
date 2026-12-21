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
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

PresentFn g_origPresent = nullptr;
Present1Fn g_origPresent1 = nullptr;
ResizeBuffersFn g_origResizeBuffers = nullptr;
ExecuteCommandListsFn g_origExecuteCommandLists = nullptr;

std::mutex g_renderMutex;
BackendType g_backend = BackendType::None;
IDXGISwapChain* g_activeSwapChain = nullptr;
bool g_imguiCreated = false;
std::atomic<bool> g_shuttingDown{false};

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
std::atomic<ID3D12CommandQueue*> g_capturedCommandQueue{nullptr};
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
std::vector<ComPtr<ID3D12Resource>> g_dx12DynamicTextures;
UINT g_dx12NextSrvSlot = 1; // Slot 0 reserved for ImGui font atlas
bool g_dx12TargetsValid = false;
DXGI_FORMAT g_dx12Format = DXGI_FORMAT_R8G8B8A8_UNORM;

thread_local int g_presentDepth = 0;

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

    hr = g_d3d11Device->CreateRenderTargetView(backBuffer.Get(), nullptr, &g_d3d11Rtv);
    if (FAILED(hr)) {
        Logger::Error("DX11 CreateRenderTargetView failed: 0x%08X", static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

bool InitDx11(IDXGISwapChain* swapChain, ComPtr<ID3D11Device> device) {
    g_d3d11Device = std::move(device);
    g_d3d11Device->GetImmediateContext(&g_d3d11Context);
    if (!g_d3d11Context) return false;

    if (!CreateDx11RenderTarget(swapChain)) return false;

    EnsureImGuiContext();
    if (!ImGui_ImplDX11_Init(g_d3d11Device.Get(), g_d3d11Context.Get())) {
        Logger::Error("ImGui_ImplDX11_Init failed");
        return false;
    }

    g_backend = BackendType::DX11;
    g_activeSwapChain = swapChain;
    Logger::Info("Initialized DX11 ImGui backend (%ux%u)", g_width, g_height);
    return true;
}

void RenderDx11(IDXGISwapChain* swapChain, float dt) {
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

    ID3D11RenderTargetView* rtv = g_d3d11Rtv.Get();
    g_d3d11Context->OMSetRenderTargets(1, &rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// ---------- DX12 ----------

void WaitForDx12GpuIdle() {
    if (!g_d3d12Queue || !g_d3d12Fence || !g_d3d12FenceEvent) return;
    UINT64 target = ++g_d3d12FenceValue;
    if (SUCCEEDED(g_d3d12Queue->Signal(g_d3d12Fence.Get(), target))) {
        if (g_d3d12Fence->GetCompletedValue() < target) {
            g_d3d12Fence->SetEventOnCompletion(target, g_d3d12FenceEvent);
            WaitForSingleObject(g_d3d12FenceEvent, 2000);
        }
    }
}

void ReleaseDx12Targets() {
    WaitForDx12GpuIdle();
    for (auto& ctx : g_dx12Frames) {
        ctx.renderTarget.Reset();
    }
    g_dx12TargetsValid = false;
}

bool CreateDx12Targets(IDXGISwapChain3* swapChain3) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain3->GetDesc(&desc)) || desc.BufferCount == 0) {
        return false;
    }

    UINT count = desc.BufferCount;
    if (g_dx12Frames.size() != count) {
        g_dx12Frames.clear();
        g_dx12Frames.resize(count);

        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeapDesc.NumDescriptors = count;
        rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(g_d3d12Device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&g_d3d12RtvHeap)))) {
            Logger::Error("DX12 CreateDescriptorHeap(RTV) failed");
            return false;
        }

        UINT rtvInc = g_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = g_d3d12RtvHeap->GetCPUDescriptorHandleForHeapStart();

        for (UINT i = 0; i < count; ++i) {
            if (FAILED(g_d3d12Device->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_dx12Frames[i].allocator)))) {
                Logger::Error("DX12 CreateCommandAllocator failed");
                return false;
            }
            g_dx12Frames[i].rtvHandle.ptr = rtvStart.ptr + static_cast<SIZE_T>(i) * rtvInc;
        }
    }

    for (UINT i = 0; i < count; ++i) {
        ComPtr<ID3D12Resource> backBuffer;
        if (FAILED(swapChain3->GetBuffer(i, IID_PPV_ARGS(&backBuffer))) || !backBuffer) {
            Logger::Error("DX12 GetBuffer(%u) failed", i);
            return false;
        }
        if (i == 0) {
            D3D12_RESOURCE_DESC rdesc = backBuffer->GetDesc();
            g_width = static_cast<uint32_t>(rdesc.Width);
            g_height = static_cast<uint32_t>(rdesc.Height);
            g_dx12Format = rdesc.Format;
        }
        g_d3d12Device->CreateRenderTargetView(backBuffer.Get(), nullptr, g_dx12Frames[i].rtvHandle);
        g_dx12Frames[i].renderTarget = std::move(backBuffer);
    }

    g_dx12TargetsValid = true;
    return true;
}

bool InitDx12(IDXGISwapChain* swapChain, ComPtr<ID3D12Device> device) {
    ID3D12CommandQueue* rawQueue = g_capturedCommandQueue.load();
    if (!rawQueue) {
        return false; // Wait until ExecuteCommandLists gives us the direct queue
    }

    ComPtr<ID3D12Device> queueDev;
    if (FAILED(rawQueue->GetDevice(IID_PPV_ARGS(&queueDev))) || queueDev.Get() != device.Get()) {
        return false;
    }

    ComPtr<IDXGISwapChain3> swapChain3;
    if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
        Logger::Error("DX12 QueryInterface(IDXGISwapChain3) failed");
        return false;
    }

    g_d3d12Device = std::move(device);
    g_d3d12Queue = rawQueue;

    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
    srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.NumDescriptors = kMaxDx12Srvs;
    srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(g_d3d12Device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&g_d3d12SrvHeap)))) {
        Logger::Error("DX12 CreateDescriptorHeap(SRV) failed");
        return false;
    }

    if (!CreateDx12Targets(swapChain3.Get())) {
        return false;
    }

    if (FAILED(g_d3d12Device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_dx12Frames[0].allocator.Get(),
            nullptr, IID_PPV_ARGS(&g_d3d12CmdList)))) {
        Logger::Error("DX12 CreateCommandList failed");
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

    if (FAILED(g_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_d3d12Fence)))) {
        Logger::Error("DX12 CreateFence failed");
        return false;
    }
    g_d3d12FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    EnsureImGuiContext();
    if (!ImGui_ImplDX12_Init(
            g_d3d12Device.Get(),
            static_cast<int>(g_dx12Frames.size()),
            g_dx12Format,
            g_d3d12SrvHeap.Get(),
            g_d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart(),
            g_d3d12SrvHeap->GetGPUDescriptorHandleForHeapStart())) {
        Logger::Error("ImGui_ImplDX12_Init failed");
        return false;
    }

    g_backend = BackendType::DX12;
    g_activeSwapChain = swapChain;
    Logger::Info("Initialized DX12 ImGui backend (%ux%u, buffers=%zu, fmt=%d)",
                 g_width, g_height, g_dx12Frames.size(), static_cast<int>(g_dx12Format));
    return true;
}

void RenderDx12(IDXGISwapChain* swapChain, float dt) {
    ComPtr<IDXGISwapChain3> swapChain3;
    if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) return;

    if (!g_dx12TargetsValid) {
        if (!CreateDx12Targets(swapChain3.Get())) return;
        ImGui_ImplDX12_CreateDeviceObjects();
    }
    if (g_width == 0 || g_height == 0 || g_dx12Frames.empty()) return;

    UINT idx = swapChain3->GetCurrentBackBufferIndex();
    if (idx >= g_dx12Frames.size()) return;

    Dx12FrameContext& ctx = g_dx12Frames[idx];
    if (!ctx.renderTarget) return;

    // Wait if this frame's allocator is still in flight on the GPU
    if (g_d3d12Fence && ctx.fenceValue != 0 && g_d3d12Fence->GetCompletedValue() < ctx.fenceValue) {
        g_d3d12Fence->SetEventOnCompletion(ctx.fenceValue, g_d3d12FenceEvent);
        WaitForSingleObject(g_d3d12FenceEvent, 1000);
    }

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(g_width), static_cast<float>(g_height));
    io.DeltaTime = dt;
    InputManager::OnNewFrame(g_width, g_height);

    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();

    FrameStats stats{};
    stats.backendName = "DX12";
    stats.width = g_width;
    stats.height = g_height;
    stats.fps = g_smoothedFps;
    Hud::UpdateAndRender(stats);

    ImGui::Render();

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

    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_d3d12CmdList.Get());

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_d3d12CmdList->ResourceBarrier(1, &barrier);

    if (FAILED(g_d3d12CmdList->Close())) return;

    ID3D12CommandList* cmdLists[] = {g_d3d12CmdList.Get()};
    if (g_origExecuteCommandLists) {
        g_origExecuteCommandLists(g_d3d12Queue.Get(), 1, cmdLists);
    } else {
        g_d3d12Queue->ExecuteCommandLists(1, cmdLists);
    }

    if (g_d3d12Fence) {
        ctx.fenceValue = ++g_d3d12FenceValue;
        g_d3d12Queue->Signal(g_d3d12Fence.Get(), ctx.fenceValue);
    }
}

// ---------- Hook Detours ----------

void OnPresentCommon(IDXGISwapChain* swapChain) {
    if (g_shuttingDown.load() || !swapChain) return;

    std::lock_guard<std::mutex> lock(g_renderMutex);
    float dt = UpdateDeltaAndFps();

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

    if (g_backend == BackendType::DX12) {
        RenderDx12(swapChain, dt);
    } else if (g_backend == BackendType::DX11) {
        RenderDx11(swapChain, dt);
    }
}

HRESULT STDMETHODCALLTYPE DetourPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    if (++g_presentDepth == 1) {
        OnPresentCommon(pSwapChain);
    }
    HRESULT hr = g_origPresent(pSwapChain, SyncInterval, Flags);
    --g_presentDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourPresent1(
    IDXGISwapChain1* pSwapChain, UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pParams) {
    if (++g_presentDepth == 1) {
        OnPresentCommon(pSwapChain);
    }
    HRESULT hr = g_origPresent1(pSwapChain, SyncInterval, PresentFlags, pParams);
    --g_presentDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE DetourResizeBuffers(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (pSwapChain == g_activeSwapChain) {
            if (g_backend == BackendType::DX11) {
                g_dx11DynamicSrvs.clear();
        g_d3d11Rtv.Reset();
            } else if (g_backend == BackendType::DX12) {
                ReleaseDx12Targets();
                InputManager::Shutdown();

    if (g_imguiCreated) {
                    ImGui_ImplDX12_InvalidateDeviceObjects();
                }
            }
        }
    }
    return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

void STDMETHODCALLTYPE DetourExecuteCommandLists(
    ID3D12CommandQueue* pQueue, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists) {
    if (!g_capturedCommandQueue.load() && pQueue) {
        D3D12_COMMAND_QUEUE_DESC desc = pQueue->GetDesc();
        if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            g_capturedCommandQueue.store(pQueue);
            Logger::Info("Captured DX12 direct command queue: %p", pQueue);
        }
    }
    g_origExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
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

bool ResolveVtables(void*& outPresent, void*& outResizeBuffers, void*& outPresent1, void*& outExecCmdLists) {
    DummyWindow dummy;
    if (!dummy.Create()) {
        Logger::Error("Failed to create dummy window");
        return false;
    }

    // Try DX12 dummy first (gives us both DXGI SwapChain1 and ID3D12CommandQueue vtables)
    ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        ComPtr<ID3D12Device> dev12;
        if (SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12)))) {
            D3D12_COMMAND_QUEUE_DESC qdesc{};
            qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            ComPtr<ID3D12CommandQueue> queue;
            if (SUCCEEDED(dev12->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue)))) {
                void** qVtable = *reinterpret_cast<void***>(queue.Get());
                outExecCmdLists = qVtable[10]; // ID3D12CommandQueue::ExecuteCommandLists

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
                        queue.Get(), dummy.hwnd, &scDesc, nullptr, nullptr, &swapChain1))) {
                    void** scVtable = *reinterpret_cast<void***>(swapChain1.Get());
                    outPresent = scVtable[8];       // IDXGISwapChain::Present
                    outResizeBuffers = scVtable[13]; // IDXGISwapChain::ResizeBuffers
                    outPresent1 = scVtable[22];     // IDXGISwapChain1::Present1
                    Logger::Info("Resolved vtables via DX12 dummy device");
                    return true;
                }
            }
        }
    }

    // Fallback: DX11 dummy
    DXGI_SWAP_CHAIN_DESC scDesc{};
    scDesc.BufferCount = 2;
    scDesc.BufferDesc.Width = 100;
    scDesc.BufferDesc.Height = 100;
    scDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.OutputWindow = dummy.hwnd;
    scDesc.SampleDesc.Count = 1;
    scDesc.Windowed = TRUE;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain> swapChain;
    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D11DeviceContext> ctx11;
    D3D_FEATURE_LEVEL fl{};
    if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &scDesc, &swapChain, &dev11, &fl, &ctx11))) {
        void** scVtable = *reinterpret_cast<void***>(swapChain.Get());
        outPresent = scVtable[8];
        outResizeBuffers = scVtable[13];

        ComPtr<IDXGISwapChain1> sc1;
        if (SUCCEEDED(swapChain.As(&sc1))) {
            void** sc1Vtable = *reinterpret_cast<void***>(sc1.Get());
            outPresent1 = sc1Vtable[22];
        }
        Logger::Info("Resolved vtables via DX11 dummy device");
        return true;
    }

    Logger::Error("Failed to resolve DXGI vtables");
    return false;
}

} // namespace

bool DxHook::Initialize() {
    void* pPresent = nullptr;
    void* pResizeBuffers = nullptr;
    void* pPresent1 = nullptr;
    void* pExecCmdLists = nullptr;

    if (!ResolveVtables(pPresent, pResizeBuffers, pPresent1, pExecCmdLists)) {
        return false;
    }

    bool ok = true;
    ok &= HookManager::CreateAndEnable(
        pPresent, reinterpret_cast<void*>(&DetourPresent),
        reinterpret_cast<void**>(&g_origPresent), "IDXGISwapChain::Present");

    ok &= HookManager::CreateAndEnable(
        pResizeBuffers, reinterpret_cast<void*>(&DetourResizeBuffers),
        reinterpret_cast<void**>(&g_origResizeBuffers), "IDXGISwapChain::ResizeBuffers");

    if (pPresent1) {
        HookManager::CreateAndEnable(
            pPresent1, reinterpret_cast<void*>(&DetourPresent1),
            reinterpret_cast<void**>(&g_origPresent1), "IDXGISwapChain1::Present1");
    }

    if (pExecCmdLists) {
        HookManager::CreateAndEnable(
            pExecCmdLists, reinterpret_cast<void*>(&DetourExecuteCommandLists),
            reinterpret_cast<void**>(&g_origExecuteCommandLists), "ID3D12CommandQueue::ExecuteCommandLists");
    }

    return ok;
}

void DxHook::Shutdown() {
    g_shuttingDown.store(true);
    std::lock_guard<std::mutex> lock(g_renderMutex);
    ItemIcons::Clear();

    if (g_backend == BackendType::DX12) {
        ReleaseDx12Targets();
        InputManager::Shutdown();

    if (g_imguiCreated) {
            ImGui_ImplDX12_Shutdown();
        }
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
        g_d3d12Queue.Reset();
        g_d3d12Device.Reset();
    } else if (g_backend == BackendType::DX11) {
        InputManager::Shutdown();

    if (g_imguiCreated) {
            ImGui_ImplDX11_Shutdown();
        }
        g_dx11DynamicSrvs.clear();
        g_d3d11Rtv.Reset();
        g_d3d11Context.Reset();
        g_d3d11Device.Reset();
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

        UINT rowPitch = (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        UINT64 uploadSize = static_cast<UINT64>(rowPitch) * height;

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
        auto* dstBytes = static_cast<uint8_t*>(mapped);
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dstBytes + static_cast<size_t>(y) * rowPitch,
                        rgba + static_cast<size_t>(y) * width * 4,
                        static_cast<size_t>(width) * 4);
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
        srcLoc.PlacedFootprint.Offset = 0;
        srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srcLoc.PlacedFootprint.Footprint.Width = width;
        srcLoc.PlacedFootprint.Footprint.Height = height;
        srcLoc.PlacedFootprint.Footprint.Depth = 1;
        srcLoc.PlacedFootprint.Footprint.RowPitch = rowPitch;

        g_d3d12UploadList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = tex.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        g_d3d12UploadList->ResourceBarrier(1, &barrier);

        if (FAILED(g_d3d12UploadList->Close())) return nullptr;

        ID3D12CommandList* lists[] = {g_d3d12UploadList.Get()};
        if (g_origExecuteCommandLists) {
            g_origExecuteCommandLists(g_d3d12Queue.Get(), 1, lists);
        } else {
            g_d3d12Queue->ExecuteCommandLists(1, lists);
        }
        WaitForDx12GpuIdle();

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
