// SPDX-License-Identifier: GPL-3.0-only
#include "Overlay.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <MinHook.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

#include "LoaderTrace.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using Microsoft::WRL::ComPtr;
using FactoryFn = HRESULT (WINAPI*)(REFIID, void**);
using SwapFn = HRESULT (STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using SwapHwndFn = HRESULT (STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using PresentFn = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Resize1Fn = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
    const UINT*, IUnknown* const*);

FactoryFn originalFactory;
FactoryFn originalFactory1;
SwapFn originalSwap;
SwapHwndFn originalSwapHwnd;
PresentFn originalPresent;
Present1Fn originalPresent1;
ResizeFn originalResize;
Resize1Fn originalResize1;
std::array<void*, 8> targets{};
std::mutex hookMutex;

template<class Fn>
bool Install(void* target, Fn hook, Fn& original) {
    std::lock_guard lock(hookMutex);
    if (!target)
        return false;
    if (original)
        return true;
    for (void*& slot : targets) {
        if (slot)
            continue;
        if (MH_CreateHook(target, reinterpret_cast<void*>(hook), reinterpret_cast<void**>(&original)) != MH_OK)
            return false;
        if (MH_EnableHook(target) != MH_OK) {
            MH_RemoveHook(target);
            original = nullptr;
            return false;
        }
        slot = target;
        return true;
    }
    return false;
}

template<class T>
void* Slot(T* object, unsigned index) {
    return (*reinterpret_cast<void***>(object))[index];
}

struct Frame {
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12CommandAllocator> allocator;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fence = 0;
};

struct Renderer {
    std::mutex mutex;
    Overlay::Draw draw = nullptr;
    void* context = nullptr;
    IDXGISwapChain* chain = nullptr;
    std::atomic<HWND> window{nullptr};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::vector<Frame> frames;
    ImGuiContext* ui = nullptr;
    HANDLE event = nullptr;
    UINT64 lastSignal = 0;
    bool platform = false;
    bool graphics = false;
    bool resizing = false;
    std::atomic<bool> open{false};
    bool loggedDraw = false;

    bool Wait(UINT64 value, DWORD timeout) const {
        if (!value || (fence && fence->GetCompletedValue() >= value))
            return true;
        if (!fence || !event || !timeout)
            return false;
        ResetEvent(event);
        return SUCCEEDED(fence->SetEventOnCompletion(value, event))
            && WaitForSingleObject(event, timeout) == WAIT_OBJECT_0
            && fence->GetCompletedValue() >= value;
    }

    void Clear() {
        if (ui) {
            ImGui::SetCurrentContext(ui);
            if (graphics) ImGui_ImplDX12_Shutdown();
            if (platform) ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext(ui);
            ui = nullptr;
        }
        graphics = platform = false;
        frames.clear();
        list.Reset();
        rtvHeap.Reset();
        srvHeap.Reset();
        fence.Reset();
        if (event) CloseHandle(event);
        event = nullptr;
        lastSignal = 0;
    }

    bool Initialize(IDXGISwapChain3* swap) {
        DXGI_SWAP_CHAIN_DESC desc{};
        ComPtr<ID3D12Device> device;
        if (FAILED(swap->GetDesc(&desc)) || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))
            || desc.BufferCount < 2 || desc.BufferCount > 16)
            return false;

        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap.NumDescriptors = desc.BufferCount;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtvHeap))))
            return false;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors = 1;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&srvHeap)))
            || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
            return false;
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
            return false;

        auto rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        frames.resize(desc.BufferCount);
        for (UINT i = 0; i < desc.BufferCount; ++i) {
            auto& frame = frames[i];
            if (FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&frame.target))) ||
                FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator))))
                return false;
            frame.rtv = rtv;
            device->CreateRenderTargetView(frame.target.Get(), nullptr, rtv);
            rtv.ptr += stride;
        }
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list))) || FAILED(list->Close()))
            return false;

        ui = ImGui::CreateContext();
        ImGui::SetCurrentContext(ui);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::StyleColorsDark();
        auto& style = ImGui::GetStyle();
        style.WindowRounding = 8.0f;
        style.FrameRounding = 5.0f;
        style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.067f, 0.09f, 0.96f);
        style.Colors[ImGuiCol_Button] = ImVec4(0.43f, 0.095f, 0.13f, 1.0f);
        style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.64f, 0.12f, 0.17f, 1.0f);
        style.Colors[ImGuiCol_CheckMark] = ImVec4(0.98f, 0.23f, 0.31f, 1.0f);
        platform = ImGui_ImplWin32_Init(window.load());
        if (!platform)
            return false;

        ImGui_ImplDX12_InitInfo info;
        info.Device = device.Get();
        info.CommandQueue = queue.Get();
        info.NumFramesInFlight = static_cast<int>(desc.BufferCount);
        info.RTVFormat = desc.BufferDesc.Format;
        info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        info.SrvDescriptorHeap = srvHeap.Get();
        info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* state,
                D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
            *cpu = state->SrvDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
            *gpu = state->SrvDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
        };
        info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*,
                D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE) {};
        graphics = ImGui_ImplDX12_Init(&info);
        return graphics;
    }

    void Render(IDXGISwapChain* current, UINT flags) {
        std::lock_guard lock(mutex);
        if (!open || chain != current || resizing || (flags & DXGI_PRESENT_TEST))
            return;
        ComPtr<IDXGISwapChain3> swap;
        if (FAILED(current->QueryInterface(IID_PPV_ARGS(&swap))))
            return;
        if (!graphics && !Initialize(swap.Get())) {
            Clear();
            open = false;
            TraceLoader("Could not initialize the DirectX 12 overlay");
            return;
        }

        const UINT index = swap->GetCurrentBackBufferIndex();
        if (index >= frames.size())
            return;
        auto& frame = frames[index];
        if (!Wait(frame.fence, 0))
            return;
        if (FAILED(frame.allocator->Reset()) || FAILED(list->Reset(frame.allocator.Get(), nullptr)))
            return;

        ImGui::SetCurrentContext(ui);
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::GetIO().MouseDrawCursor = true;
        ImGui::NewFrame();
        draw(context);
        ImGui::Render();

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = frame.target.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        list->ResourceBarrier(1, &barrier);
        list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
        ID3D12DescriptorHeap* heaps[] = {srvHeap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list.Get());
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &barrier);
        if (FAILED(list->Close()))
            return;
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (SUCCEEDED(queue->Signal(fence.Get(), lastSignal + 1))) {
            frame.fence = ++lastSignal;
        } else {
            open = false;
            TraceLoader("Could not signal the overlay fence");
        }
        if (!loggedDraw) {
            loggedDraw = true;
            TraceLoader("In-game DirectX 12 overlay submitted");
        }
    }
};

std::atomic<Renderer*> renderer{nullptr};
thread_local bool insidePresent = false;

HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* self, UINT sync, UINT flags) {
    if (insidePresent)
        return originalPresent(self, sync, flags);
    insidePresent = true;
    if (auto* ui = renderer.load()) ui->Render(self, flags);
    const HRESULT result = originalPresent(self, sync, flags);
    insidePresent = false;
    return result;
}

HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain1* self, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* args) {
    if (insidePresent)
        return originalPresent1(self, sync, flags, args);
    insidePresent = true;
    if (auto* ui = renderer.load()) ui->Render(self, flags);
    const HRESULT result = originalPresent1(self, sync, flags, args);
    insidePresent = false;
    return result;
}

template<class ResizeCall>
HRESULT WithResize(IDXGISwapChain* self, ResizeCall resize) {
    auto* ui = renderer.load();
    if (!ui)
        return resize();
    {
        std::unique_lock lock(ui->mutex);
        if (ui->chain != self || ui->resizing) {
            lock.unlock();
            return resize();
        }
        if (!ui->Wait(ui->lastSignal, 1500))
            return DXGI_ERROR_WAS_STILL_DRAWING;
        ui->resizing = true;
        ui->Clear();
    }
    const HRESULT result = resize();
    {
        std::lock_guard lock(ui->mutex);
        ui->resizing = false;
    }
    return result;
}

HRESULT STDMETHODCALLTYPE Resize(IDXGISwapChain* self, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags) {
    return WithResize(self, [&]{ return originalResize(self, n, w, h, f, flags); });
}

HRESULT STDMETHODCALLTYPE Resize1(IDXGISwapChain3* self, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags,
        const UINT* masks, IUnknown* const* queues) {
    return WithResize(self, [&]{ return originalResize1(self, n, w, h, f, flags, masks, queues); });
}

void Capture(IDXGISwapChain* self, IUnknown* source, HWND window) {
    auto* ui = renderer.load();
    if (!ui || !window)
        return;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swap;
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != GetCurrentProcessId() || FAILED(source->QueryInterface(IID_PPV_ARGS(&queue)))
        || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || FAILED(self->QueryInterface(IID_PPV_ARGS(&swap))))
        return;

    const bool present = Install(Slot(swap.Get(), 8), &Present, originalPresent);
    const bool present1 = Install(Slot(swap.Get(), 22), &Present1, originalPresent1);
    const bool resize = Install(Slot(swap.Get(), 13), &Resize, originalResize);
    const bool resize1 = Install(Slot(swap.Get(), 39), &Resize1, originalResize1);
    if ((!present && !present1) || !resize || !resize1) {
        TraceLoader("Could not hook the game's DXGI swap chain");
        return;
    }

    std::lock_guard lock(ui->mutex);
    if (ui->chain == self || ui->resizing || !ui->Wait(ui->lastSignal, 1500))
        return;
    ui->Clear();
    ui->chain = self;
    ui->window = window;
    ui->queue = queue;
    TraceLoader("Captured game swap chain and its DirectX 12 queue");
}

HRESULT STDMETHODCALLTYPE CreateSwap(IDXGIFactory* self, IUnknown* queue,
        DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** swap) {
    const HRESULT result = originalSwap(self, queue, desc, swap);
    if (SUCCEEDED(result) && queue && desc && swap && *swap)
        Capture(*swap, queue, desc->OutputWindow);
    return result;
}

HRESULT STDMETHODCALLTYPE CreateSwapHwnd(IDXGIFactory2* self, IUnknown* queue, HWND window,
        const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full, IDXGIOutput* output,
        IDXGISwapChain1** swap) {
    const HRESULT result = originalSwapHwnd(self, queue, window, desc, full, output, swap);
    if (SUCCEEDED(result) && queue && swap && *swap)
        Capture(*swap, queue, window);
    return result;
}

void HookFactory(void** factory) {
    if (!factory || !*factory)
        return;
    ComPtr<IDXGIFactory> dxgi;
    if (FAILED(static_cast<IUnknown*>(*factory)->QueryInterface(IID_PPV_ARGS(&dxgi))))
        return;
    Install(Slot(dxgi.Get(), 10), &CreateSwap, originalSwap);
    ComPtr<IDXGIFactory2> dxgi2;
    if (SUCCEEDED(dxgi.As(&dxgi2)))
        Install(Slot(dxgi2.Get(), 15), &CreateSwapHwnd, originalSwapHwnd);
}

HRESULT WINAPI CreateFactory(REFIID iid, void** factory) {
    const HRESULT result = originalFactory(iid, factory);
    if (SUCCEEDED(result)) HookFactory(factory);
    return result;
}

HRESULT WINAPI CreateFactory1(REFIID iid, void** factory) {
    const HRESULT result = originalFactory1(iid, factory);
    if (SUCCEEDED(result)) HookFactory(factory);
    return result;
}
}

bool Overlay::Start(Draw draw, void* context) {
    const HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    const auto status = MH_Initialize();
    if (!dxgi || (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED))
        return false;
    auto* instance = new Renderer;
    instance->draw = draw;
    instance->context = context;
    renderer.store(instance);
    const bool base = Install(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory")),
        &CreateFactory, originalFactory);
    const bool extended = Install(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1")),
        &CreateFactory1, originalFactory1);
    if (!base && !extended) {
        renderer.store(nullptr);
        delete instance;
        return false;
    }
    return true;
}

void Overlay::Stop() {
    // The release SDK only unloads plugins at process shutdown.
    renderer.store(nullptr);
    for (void* target : targets)
        if (target) MH_DisableHook(target);
}

bool Overlay::Input(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* instance = renderer.load();
    if (!instance)
        return false;
    if (window != instance->window.load())
        return false;

    if (wParam == VK_F7 && message == WM_KEYDOWN) {
        return true;
    }
    if (wParam == VK_F7 && message == WM_KEYUP) {
        const bool opening = !instance->open.load();
        instance->open.store(opening);
        TraceLoader(opening ? "F7 opened the in-game overlay" : "F7 closed the in-game overlay");
        return true;
    }
    if (!instance->open)
        return false;
    if (wParam == VK_ESCAPE && message == WM_KEYUP) {
        instance->open = false;
        return true;
    }
    std::unique_lock lock(instance->mutex, std::try_to_lock);
    if (lock.owns_lock() && instance->ui) {
        ImGui::SetCurrentContext(instance->ui);
        ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam);
    }
    return (message >= WM_KEYFIRST && message <= WM_KEYLAST)
        || (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)
        || message == WM_INPUT;
}

bool Overlay::IsOpen() {
    const auto* instance = renderer.load();
    return instance && instance->open.load();
}

bool Overlay::GameInputAvailable() {
    const auto* instance = renderer.load();
    if (!instance || instance->open.load())
        return false;
    const HWND window = instance->window.load();
    return window && window == GetForegroundWindow();
}
