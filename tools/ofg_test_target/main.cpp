#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <windows.h>
#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

uint64_t qpc_now_us(uint64_t freq_hz) {
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    if (cnt.QuadPart <= 0 || freq_hz == 0) return 0ULL;
    const uint64_t q = static_cast<uint64_t>(cnt.QuadPart);
    return (q / freq_hz) * 1000000ULL + ((q % freq_hz) * 1000000ULL) / freq_hz;
}

void qpc_sleep_until_us(HANDLE timer, uint64_t freq_hz, uint64_t target_us) {
    uint64_t now = qpc_now_us(freq_hz);
    if (now >= target_us) return;

    constexpr uint64_t kSpinMarginUs = 300;
    while ((now = qpc_now_us(freq_hz)) + kSpinMarginUs < target_us) {
        const uint64_t wait_us = (target_us - now) - kSpinMarginUs;
        if (timer) {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(wait_us * 10ULL);
            if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                const DWORD timeout_ms = static_cast<DWORD>(std::min<uint64_t>(wait_us / 1000ULL + 50ULL, 60000ULL));
                WaitForSingleObject(timer, timeout_ms);
                continue;
            }
        }
        const DWORD ms = static_cast<DWORD>(std::min<uint64_t>(wait_us / 1000ULL, 50ULL));
        if (ms == 0) break;
        Sleep(ms);
    }

    const uint64_t spin_start = qpc_now_us(freq_hz);
    while (qpc_now_us(freq_hz) < target_us) {
        if (qpc_now_us(freq_hz) - spin_start > 1500ULL) break;
        _mm_pause();
    }
}

// Window events a game puts a capture session through, on a repeating 12 s cycle.
class LifecycleScript {
public:
    LifecycleScript(HWND hwnd, int x, int y, int w, int h) : hwnd_(hwnd), x_(x), y_(y), w_(w), h_(h) {}

    // Returns true while the "game" should stop presenting (simulated loading freeze).
    bool step(double elapsed_s) {
        const double t = std::fmod(elapsed_s, 12.0);
        const int phase = static_cast<int>(t);
        if (phase == 3 || phase == 4) {
            // Drag-resize: a new size every frame.
            const int d = static_cast<int>(60.0 * std::sin(t * 12.0));
            SetWindowPos(hwnd_, nullptr, x_, y_, w_ + d, h_ + d / 2, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (phase != last_phase_) {
            last_phase_ = phase;
            switch (phase) {
            case 0: focus_self(); break;
            case 1: move_to_other_monitor(); break;
            case 2: place(x_, y_, w_ * 3 / 4, h_ * 3 / 4); break;
            case 5: place(x_, y_, w_, h_); break;
            case 6: ShowWindow(hwnd_, SW_SHOWMINNOACTIVE); break;
            case 7: ShowWindow(hwnd_, SW_SHOWNOACTIVATE); break;
            case 8: ShowWindow(hwnd_, SW_HIDE); break;
            case 9: ShowWindow(hwnd_, SW_SHOWNOACTIVATE); focus_self(); break;
            case 11: focus_other(); break;
            default: break;
            }
        }
        return phase == 10;
    }

private:
    void focus_self() {
        if (other_) {
            DestroyWindow(other_);
            other_ = nullptr;
        }
        SetForegroundWindow(hwnd_);
    }

    void focus_other() {
        other_ = CreateWindowExW(0, L"STATIC", L"ofg-test-other", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 x_ + 40, y_ + 40, 240, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (other_) SetForegroundWindow(other_);
    }

    void move_to_other_monitor() {
        struct Search { HMONITOR current; RECT found; bool ok; } search{
            MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), {}, false};
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT rc, LPARAM lp) -> BOOL {
            auto* s = reinterpret_cast<Search*>(lp);
            if (mon == s->current) return TRUE;
            s->found = *rc;
            s->ok = true;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
        if (search.ok) {
            place(search.found.left + 40, search.found.top + 40, w_, h_);
        } else {
            place(x_ + 80, y_ + 40, w_, h_);
        }
    }

    void place(int x, int y, int w, int h) {
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    HWND hwnd_;
    int x_, y_, w_, h_;
    int last_phase_ = -1;
    HWND other_ = nullptr;
};

LRESULT CALLBACK target_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int main(int argc, char** argv) {
    SetDllDirectoryW(L"");
    double seconds = 3.5;
    double fps = 60.0;
    double jitter_pct = 0.0;
    std::vector<uint64_t> frame_times_us;
    int gpu_load = 0;
    bool lifecycle = false;
    int width = 320;
    int height = 240;
    int pos_x = 48;
    int pos_y = 48;
    try {
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                std::cout << "Usage: ofg-test-target [--seconds N] [--fps N] [--jitter-pct N] [--frame-times FILE] [--gpu-load COPIES] [--lifecycle] [--width PX] [--height PX] [--x PX] [--y PX]\n";
                return 0;
            } else if (arg == "--seconds" && i + 1 < argc) {
                seconds = std::max(0.1, std::stod(argv[++i]));
            } else if (arg == "--fps" && i + 1 < argc) {
                fps = std::max(1.0, std::stod(argv[++i]));
            } else if (arg == "--jitter-pct" && i + 1 < argc) {
                jitter_pct = std::clamp(std::stod(argv[++i]), 0.0, 90.0);
            } else if (arg == "--frame-times" && i + 1 < argc) {
                // Replays recorded frame times: one duration in milliseconds per line, looped.
                std::ifstream in(argv[++i]);
                for (double ms = 0.0; in >> ms;) {
                    frame_times_us.push_back(static_cast<uint64_t>(std::clamp(ms, 1.0, 1000.0) * 1000.0));
                }
                if (frame_times_us.empty()) {
                    std::cerr << "--frame-times: no frame times read\n";
                    return 1;
                }
            } else if (arg == "--lifecycle") {
                lifecycle = true;
            } else if (arg == "--gpu-load" && i + 1 < argc) {
                gpu_load = std::clamp(std::stoi(argv[++i]), 0, 1000);
            } else if (arg == "--width" && i + 1 < argc) {
                width = std::max(64, std::stoi(argv[++i]));
            } else if (arg == "--height" && i + 1 < argc) {
                height = std::max(64, std::stoi(argv[++i]));
            } else if (arg == "--x" && i + 1 < argc) {
                pos_x = std::stoi(argv[++i]);
            } else if (arg == "--y" && i + 1 < argc) {
                pos_y = std::stoi(argv[++i]);
            }
        }
    } catch (const std::exception& ex) {
        std::cerr << "Invalid argument: " << ex.what() << "\n";
        return 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = target_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OfgTestTargetClass";
    RegisterClassExW(&wc);

    const int kWidth = width;
    const int kHeight = height;

    HWND hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"ofg-test-target-window",
        WS_POPUP,
        pos_x, pos_y, kWidth, kHeight,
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

    // Optional synthetic GPU load: N full copies of a 4K RGBA16F surface per frame (64 MB each).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> load_tex[2];
    if (gpu_load > 0) {
        D3D11_TEXTURE2D_DESC ld{};
        ld.Width = 3840;
        ld.Height = 2160;
        ld.MipLevels = 1;
        ld.ArraySize = 1;
        ld.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        ld.SampleDesc.Count = 1;
        ld.Usage = D3D11_USAGE_DEFAULT;
        ld.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&ld, nullptr, &load_tex[0])) ||
            FAILED(device->CreateTexture2D(&ld, nullptr, &load_tex[1]))) {
            std::cerr << "Failed to create GPU load textures\n";
            return 1;
        }
    }

    LARGE_INTEGER freq_li{};
    QueryPerformanceFrequency(&freq_li);
    const uint64_t qpc_freq = freq_li.QuadPart > 0 ? static_cast<uint64_t>(freq_li.QuadPart) : 10000000ULL;
    HANDLE pace_timer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!pace_timer) {
        pace_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    const uint64_t t0_us = qpc_now_us(qpc_freq);
    const uint64_t frame_period_us = static_cast<uint64_t>(std::llround(1000000.0 / fps));
    uint64_t next_frame_us = t0_us;
    uint32_t jitter_rng = 0x9E3779B9u;  // fixed seed: runs are repeatable
    int frame = 0;
    LifecycleScript script(hwnd, pos_x, pos_y, kWidth, kHeight);
    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                if (pace_timer) CloseHandle(pace_timer);
                DestroyWindow(hwnd);
                return 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const uint64_t now_us = qpc_now_us(qpc_freq);
        double elapsed = static_cast<double>(now_us - t0_us) / 1000000.0;
        if (elapsed >= seconds) {
            break;
        }
        if (lifecycle && script.step(elapsed)) {
            Sleep(10);
            next_frame_us = qpc_now_us(qpc_freq);
            continue;
        }

        const float bg[4] = {0.10f, 0.16f, 0.28f, 1.0f};
        ctx1->ClearRenderTargetView(rtv.Get(), bg);

        // Moving bright bar at 6 px/frame
        const int bar_w = std::max(32, kWidth / 10);
        LONG bx = (frame * 6) % std::max(1, kWidth - bar_w);
        D3D11_RECT bar{bx, kHeight / 4, bx + bar_w, (kHeight * 3) / 4};
        const float bar_col[4] = {0.95f, 0.45f, 0.15f, 1.0f};
        ctx1->ClearView(rtv.Get(), bar_col, &bar, 1);

        // Static white HUD crossbars at fixed window coordinates
        D3D11_RECT hud[2] = {
            {24, 24, 96, 26},
            {59, 12, 61, 40},
        };
        const float white[4] = {0.98f, 0.98f, 0.98f, 1.0f};
        ctx1->ClearView(rtv.Get(), white, hud, 2);

        for (int i = 0; i < gpu_load; ++i) {
            context->CopyResource(load_tex[(i + 1) & 1].Get(), load_tex[i & 1].Get());
        }

        sc->Present(0, 0);
        ++frame;

        uint64_t this_period_us = frame_period_us;
        if (jitter_pct > 0.0) {
            // Uniform frame-time jitter of +/- jitter_pct, to mimic a game with uneven pacing.
            jitter_rng ^= jitter_rng << 13;
            jitter_rng ^= jitter_rng >> 17;
            jitter_rng ^= jitter_rng << 5;
            const double u = static_cast<double>(jitter_rng) / 4294967295.0 * 2.0 - 1.0;
            this_period_us = static_cast<uint64_t>(
                static_cast<double>(frame_period_us) * (1.0 + u * jitter_pct / 100.0));
        }
        if (!frame_times_us.empty()) {
            this_period_us = frame_times_us[static_cast<size_t>(frame) % frame_times_us.size()];
        }
        next_frame_us += this_period_us;
        const uint64_t after_us = qpc_now_us(qpc_freq);
        if (after_us > next_frame_us + frame_period_us) {
            next_frame_us = after_us;
        }
        qpc_sleep_until_us(pace_timer, qpc_freq, next_frame_us);
    }

    const double total_s = static_cast<double>(qpc_now_us(qpc_freq) - t0_us) / 1000000.0;
    std::cout << "ofg-test-target rendered " << frame << " frames in " << total_s
              << " s (" << (total_s > 0.0 ? static_cast<double>(frame) / total_s : 0.0) << " FPS)\n";

    if (pace_timer) CloseHandle(pace_timer);
    DestroyWindow(hwnd);
    return 0;
}
