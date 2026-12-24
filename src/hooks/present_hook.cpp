#include "hooks/present_hook.hpp"

#include "common/log.hpp"

#include <MinHook.h>
#include <atomic>
#include <chrono>
#include <mutex>

namespace swbfvr::hooks {

namespace {

using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

PresentFn g_orig_present = nullptr;
ResizeBuffersFn g_orig_resize = nullptr;
void* g_present_target = nullptr;
void* g_resize_target = nullptr;

PresentCallback g_on_present;
PresentCallback g_on_post_present;
ResizeCallback g_on_resize;
std::mutex g_cb_mutex;
std::atomic<uint64_t> g_present_count{0};
std::atomic<bool> g_force_no_vsync{false};
std::atomic<float> g_dxgi_present_ms{0.0f};
bool g_installed = false;

HRESULT WINAPI detour_present(IDXGISwapChain* swap_chain, UINT sync_interval, UINT flags) {
    g_present_count.fetch_add(1, std::memory_order_relaxed);

    if (swap_chain != nullptr) {
        ID3D11Device* dev = nullptr;
        if (SUCCEEDED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) &&
            dev != nullptr) {
            ID3D11DeviceContext* ctx = nullptr;
            dev->GetImmediateContext(&ctx);
            if (ctx != nullptr) {
                PresentCallback cb;
                {
                    std::lock_guard<std::mutex> lock(g_cb_mutex);
                    cb = g_on_present;
                }
                if (cb) {
                    cb(swap_chain, dev, ctx);
                }
                ctx->Release();
            }
            dev->Release();
        }
    }

    const bool no_vsync = g_force_no_vsync.load(std::memory_order_relaxed);
    const UINT eff_sync = no_vsync ? 0u : sync_interval;
    const UINT eff_flags = (no_vsync && sync_interval != 0u) ? 0u : flags;
    if (!g_orig_present) {
        return S_OK;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const HRESULT hr = g_orig_present(swap_chain, eff_sync, eff_flags);
    const float dt_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const float prev = g_dxgi_present_ms.load(std::memory_order_relaxed);
    const float next = (prev <= 0.0f) ? dt_ms : (0.92f * prev + 0.08f * dt_ms);
    g_dxgi_present_ms.store(next, std::memory_order_relaxed);

    if (SUCCEEDED(hr) && swap_chain != nullptr) {
        PresentCallback post_cb;
        {
            std::lock_guard<std::mutex> lock(g_cb_mutex);
            post_cb = g_on_post_present;
        }
        if (post_cb) {
            ID3D11Device* dev = nullptr;
            if (SUCCEEDED(swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) &&
                dev != nullptr) {
                ID3D11DeviceContext* ctx = nullptr;
                dev->GetImmediateContext(&ctx);
                if (ctx != nullptr) {
                    post_cb(swap_chain, dev, ctx);
                    ctx->Release();
                }
                dev->Release();
            }
        }
    }
    return hr;
}

HRESULT WINAPI detour_resize_buffers(IDXGISwapChain* swap_chain,
                                     UINT buffer_count,
                                     UINT width,
                                     UINT height,
                                     DXGI_FORMAT new_format,
                                     UINT swap_chain_flags) {
    {
        ResizeCallback cb;
        {
            std::lock_guard<std::mutex> lock(g_cb_mutex);
            cb = g_on_resize;
        }
        if (cb) {
            cb(swap_chain, width, height);
        }
    }
    return g_orig_resize
        ? g_orig_resize(swap_chain, buffer_count, width, height, new_format, swap_chain_flags)
        : S_OK;
}

LRESULT CALLBACK dummy_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool install_present_hook(PresentCallback on_present,
                          ResizeCallback on_resize,
                          PresentCallback on_post_present) {
    if (g_installed) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(g_cb_mutex);
        g_on_present = std::move(on_present);
        g_on_post_present = std::move(on_post_present);
        g_on_resize = std::move(on_resize);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = dummy_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SWBFVR_DummyDX11";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (hwnd == nullptr) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        log::write("present_hook: CreateWindowExW failed (%lu)", GetLastError());
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 64;
    sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    IDXGISwapChain* dummy_sc = nullptr;
    ID3D11Device* dummy_dev = nullptr;
    ID3D11DeviceContext* dummy_ctx = nullptr;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        &fl, 1, D3D11_SDK_VERSION, &sd,
        &dummy_sc, &dummy_dev, nullptr, &dummy_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            &fl, 1, D3D11_SDK_VERSION, &sd,
            &dummy_sc, &dummy_dev, nullptr, &dummy_ctx);
    }

    if (FAILED(hr) || dummy_sc == nullptr) {
        if (dummy_ctx) dummy_ctx->Release();
        if (dummy_dev) dummy_dev->Release();
        if (dummy_sc) dummy_sc->Release();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        log::write("present_hook: dummy D3D11CreateDeviceAndSwapChain failed: 0x%08X", hr);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(dummy_sc);
    g_present_target = vtable[8];
    g_resize_target = vtable[13];

    dummy_ctx->Release();
    dummy_dev->Release();
    dummy_sc->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (MH_CreateHook(g_present_target, reinterpret_cast<void*>(&detour_present),
                      reinterpret_cast<void**>(&g_orig_present)) != MH_OK ||
        MH_CreateHook(g_resize_target, reinterpret_cast<void*>(&detour_resize_buffers),
                      reinterpret_cast<void**>(&g_orig_resize)) != MH_OK) {
        log::write("present_hook: MH_CreateHook failed");
        return false;
    }

    if (MH_EnableHook(g_present_target) != MH_OK ||
        MH_EnableHook(g_resize_target) != MH_OK) {
        log::write("present_hook: MH_EnableHook failed");
        return false;
    }

    g_installed = true;
    log::write("present_hook: installed (Present=%p, ResizeBuffers=%p)",
               g_present_target, g_resize_target);
    return true;
}

void remove_present_hook() {
    if (!g_installed) {
        return;
    }
    if (g_present_target) {
        MH_DisableHook(g_present_target);
        MH_RemoveHook(g_present_target);
        g_present_target = nullptr;
    }
    if (g_resize_target) {
        MH_DisableHook(g_resize_target);
        MH_RemoveHook(g_resize_target);
        g_resize_target = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_cb_mutex);
        g_on_present = nullptr;
        g_on_post_present = nullptr;
        g_on_resize = nullptr;
    }
    g_installed = false;
}

void set_present_force_no_vsync(bool enable) {
    g_force_no_vsync.store(enable, std::memory_order_relaxed);
}

uint64_t get_present_count() {
    return g_present_count.load(std::memory_order_relaxed);
}

double get_avg_dxgi_present_ms() {
    return static_cast<double>(g_dxgi_present_ms.load(std::memory_order_relaxed));
}

}  // namespace swbfvr::hooks
