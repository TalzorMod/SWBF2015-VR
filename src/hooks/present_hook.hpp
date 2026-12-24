#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <functional>

namespace swbfvr::hooks {

using PresentCallback = std::function<void(IDXGISwapChain*, ID3D11Device*, ID3D11DeviceContext*)>;
using ResizeCallback = std::function<void(IDXGISwapChain*, UINT, UINT)>;

bool install_present_hook(PresentCallback on_present,
                          ResizeCallback on_resize,
                          PresentCallback on_post_present = nullptr);
void remove_present_hook();
void set_present_force_no_vsync(bool enable);
uint64_t get_present_count();
double get_avg_dxgi_present_ms();

}  // namespace swbfvr::hooks
