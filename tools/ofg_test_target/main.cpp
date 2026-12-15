#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <thread>

namespace {

LRESULT CALLBACK target_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int main(int argc, char** argv) {
    double seconds = 3.5;
    double fps = 60.0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--seconds" && i + 1 < argc) {
            seconds = std::stod(argv[++i]);
        } else if (arg == "--fps" && i + 1 < argc) {
            fps = std::max(1.0, std::stod(argv[++i]));
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = target_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OfgTestTargetClass";
    RegisterClassExW(&wc);

    constexpr int kWidth = 320;
    constexpr int kHeight = 240;

    HWND hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"ofg-test-target-window",
        WS_POPUP,
        48, 48, kWidth, kHeight,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        std::cerr << "CreateWindowExW failed\n";
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        std::cerr << "CreateDXGIFactory1 failed\n";
        return 1;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, 2, D3D11_SDK_VERSION, &device, nullptr, &context))) {
        if (FAILED(D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels, 2, D3D11_SDK_VERSION, &device, nullptr, &context))) {
            std::cerr << "D3D11CreateDevice failed\n";
            return 1;
        }
    }

    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ctx1;
    if (FAILED(context.As(&ctx1))) {
        std::cerr << "ID3D11DeviceContext1 unavailable\n";
        return 1;
    }

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width = kWidth;
    sc_desc.Height = kHeight;
    sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = 2;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> sc;
    if (FAILED(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc))) {
        std::cerr << "CreateSwapChainForHwnd failed\n";
        return 1;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&backbuffer))) ||
        FAILED(device->CreateRenderTargetView(backbuffer.Get(), nullptr, &rtv))) {
        std::cerr << "Failed to create RTV\n";
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const auto frame_period = std::chrono::microseconds(static_cast<int64_t>(std::llround(1000000.0 / fps)));
    auto next_frame_tp = t0;
    int frame = 0;
    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                DestroyWindow(hwnd);
                return 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - t0).count();
        if (elapsed >= seconds) {
            break;
        }

        const float bg[4] = {0.10f, 0.16f, 0.28f, 1.0f};
        ctx1->ClearRenderTargetView(rtv.Get(), bg);

        // Moving bright bar at 6 px/frame
        LONG bx = (frame * 6) % (kWidth - 32);
        D3D11_RECT bar{bx, 60, bx + 32, 180};
        const float bar_col[4] = {0.95f, 0.45f, 0.15f, 1.0f};
        ctx1->ClearView(rtv.Get(), bar_col, &bar, 1);

        // Static white HUD crossbars at fixed window coordinates
        D3D11_RECT hud[2] = {
            {24, 24, 96, 26},
            {59, 12, 61, 40},
        };
        const float white[4] = {0.98f, 0.98f, 0.98f, 1.0f};
        ctx1->ClearView(rtv.Get(), white, hud, 2);

        sc->Present(0, 0);
        ++frame;

        next_frame_tp += frame_period;
        const auto after = std::chrono::steady_clock::now();
        if (next_frame_tp > after + std::chrono::milliseconds(2)) {
            std::this_thread::sleep_until(next_frame_tp - std::chrono::milliseconds(1));
        }
        while (std::chrono::steady_clock::now() < next_frame_tp) {
            std::this_thread::yield();
        }
    }

    DestroyWindow(hwnd);
    return 0;
}
