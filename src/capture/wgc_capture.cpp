#include "capture/wgc_capture.h"

#include "core/hr_check.h"

#include <roapi.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <mutex>

namespace ofg {

namespace {

// Explicit COM interfaces so compilation succeeds on Windows 10 SDK 10.0.19041.0+
struct __declspec(uuid("2c39ae40-7d2e-5044-804e-8b6799d4cf9e")) IOfgGraphicsCaptureSession2 : IInspectable {
    virtual HRESULT __stdcall get_IsCursorCaptureEnabled(boolean* value) = 0;
    virtual HRESULT __stdcall put_IsCursorCaptureEnabled(boolean value) = 0;
};

struct __declspec(uuid("f2cdd966-22ae-5ea1-9596-3a289344c3be")) IOfgGraphicsCaptureSession3 : IInspectable {
    virtual HRESULT __stdcall get_IsBorderRequired(boolean* value) = 0;
    virtual HRESULT __stdcall put_IsBorderRequired(boolean value) = 0;
};

struct __declspec(uuid("67c0ea62-1f85-5061-925a-239be0ac09cb")) IOfgGraphicsCaptureSession5 : IInspectable {
    virtual HRESULT __stdcall get_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan* value) = 0;
    virtual HRESULT __stdcall put_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan value) = 0;
};

void close_winrt_object(IUnknown* obj) {
    if (!obj) return;
    Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
    if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(&closable))) && closable) {
        closable->Close();
    }
}

uint64_t query_qpc_us(uint64_t freq_hz) {
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    if (cnt.QuadPart <= 0 || freq_hz == 0) return 0ULL;
    const uint64_t q = static_cast<uint64_t>(cnt.QuadPart);
    return (q / freq_hz) * 1000000ULL + ((q % freq_hz) * 1000000ULL) / freq_hz;
}

} // namespace

struct WgcCapture::Impl {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice> winrt_device;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem> item;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> frame_pool;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> session;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> crop_tex;
    uint32_t crop_w = 0;
    uint32_t crop_h = 0;
    DXGI_FORMAT crop_fmt = DXGI_FORMAT_UNKNOWN;
    ABI::Windows::Graphics::SizeInt32 pool_size{};
    EventRegistrationToken frame_arrived_token{};
    bool has_token = false;
    bool active = false;
    uint64_t qpc_freq = 10000000ULL;
    HANDLE frame_event = nullptr;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> pending_frame;
    uint64_t pending_arrival_qpc_us = 0;
    FrameCallback callback;
    std::mutex mu;

    ID3D11Texture2D* prepare_texture(
        ID3D11Device* device,
        ID3D11Texture2D* tex,
        const ABI::Windows::Graphics::SizeInt32& content_size,
        uint32_t& out_w,
        uint32_t& out_h) {
        if (!device || !tex || content_size.Width <= 0 || content_size.Height <= 0) {
            return nullptr;
        }

        D3D11_TEXTURE2D_DESC tdesc{};
        tex->GetDesc(&tdesc);
        const uint32_t valid_w = std::min<uint32_t>(static_cast<uint32_t>(content_size.Width), tdesc.Width);
        const uint32_t valid_h = std::min<uint32_t>(static_cast<uint32_t>(content_size.Height), tdesc.Height);
        if (valid_w < 16 || valid_h < 16) {
            return nullptr;
        }
        if (tdesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
            return nullptr;
        }

        if (tdesc.Width == valid_w && tdesc.Height == valid_h) {
            out_w = valid_w;
            out_h = valid_h;
            return tex;
        }

        if (!context) {
            return nullptr;
        }

        if (!crop_tex || crop_w != valid_w || crop_h != valid_h || crop_fmt != tdesc.Format) {
            D3D11_TEXTURE2D_DESC cdesc{};
            cdesc.Width = valid_w;
            cdesc.Height = valid_h;
            cdesc.MipLevels = 1;
            cdesc.ArraySize = 1;
            cdesc.Format = tdesc.Format;
            cdesc.SampleDesc.Count = 1;
            cdesc.Usage = D3D11_USAGE_DEFAULT;
            cdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&cdesc, nullptr, &crop_tex))) {
                crop_tex.Reset();
                return nullptr;
            }
            crop_w = valid_w;
            crop_h = valid_h;
            crop_fmt = tdesc.Format;
        }

        D3D11_BOX src_box{0, 0, 0, valid_w, valid_h, 1};
        context->CopySubresourceRegion(crop_tex.Get(), 0, 0, 0, 0, tex, 0, &src_box);
        out_w = valid_w;
        out_h = valid_h;
        return crop_tex.Get();
    }
};

WgcCapture::WgcCapture(ID3D11Device* device)
    : device_(device), impl_(std::make_shared<Impl>()) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    impl_->qpc_freq = freq.QuadPart > 0 ? static_cast<uint64_t>(freq.QuadPart) : 10000000ULL;
    impl_->frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

WgcCapture::~WgcCapture() {
    stop();
    if (impl_) {
        HANDLE ev = nullptr;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            ev = impl_->frame_event;
            impl_->frame_event = nullptr;
        }
        if (ev) {
            CloseHandle(ev);
        }
    }
}

HANDLE WgcCapture::frame_event() const {
    if (!impl_) return nullptr;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->frame_event;
}

void WgcCapture::start(HWND target_hwnd, FrameCallback on_frame) {
    stop();

    device_->GetImmediateContext(&impl_->context);

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    throw_if_failed(device_->QueryInterface(IID_PPV_ARGS(&dxgi_dev)), "QueryInterface(IDXGIDevice) failed");

    Microsoft::WRL::ComPtr<IInspectable> inspectable_dev;
    throw_if_failed(
        CreateDirect3D11DeviceFromDXGIDevice(dxgi_dev.Get(), &inspectable_dev),
        "CreateDirect3D11DeviceFromDXGIDevice failed");
    throw_if_failed(inspectable_dev.As(&impl_->winrt_device), "QueryInterface(IDirect3DDevice) failed");

    Microsoft::WRL::Wrappers::HStringReference item_class_id(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem);
    Microsoft::WRL::ComPtr<IGraphicsCaptureItemInterop> interop;
    throw_if_failed(
        RoGetActivationFactory(item_class_id.Get(), IID_PPV_ARGS(&interop)),
        "RoGetActivationFactory(GraphicsCaptureItem) failed");

    throw_if_failed(
        interop->CreateForWindow(
            target_hwnd,
            IID_PPV_ARGS(&impl_->item)),
        "IGraphicsCaptureItemInterop::CreateForWindow failed");

    ABI::Windows::Graphics::SizeInt32 size{};
    throw_if_failed(impl_->item->get_Size(&size), "IGraphicsCaptureItem::get_Size failed");
    if (size.Width <= 0 || size.Height <= 0) {
        throw std::runtime_error("Target window has zero capture size");
    }
    impl_->pool_size = size;

    Microsoft::WRL::Wrappers::HStringReference pool_class_id(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool);
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2> pool_statics2;
    throw_if_failed(
        RoGetActivationFactory(pool_class_id.Get(), IID_PPV_ARGS(&pool_statics2)),
        "RoGetActivationFactory(Direct3D11CaptureFramePoolStatics2) failed");

    throw_if_failed(
        pool_statics2->CreateFreeThreaded(
            impl_->winrt_device.Get(),
            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
            3,
            impl_->pool_size,
            &impl_->frame_pool),
        "CreateFreeThreaded failed");

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->callback = std::move(on_frame);
        if (impl_->pending_frame) {
            close_winrt_object(impl_->pending_frame.Get());
            impl_->pending_frame.Reset();
        }
        impl_->pending_arrival_qpc_us = 0;
        impl_->active = true;
        if (impl_->frame_event) {
            ResetEvent(impl_->frame_event);
        }
    }

    ID3D11Device* dev_raw = device_;
    std::weak_ptr<Impl> weak_impl = impl_;
    auto handler = Microsoft::WRL::Callback<
        Microsoft::WRL::Implements<
            Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
            __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable,
            Microsoft::WRL::FtmBase>>(
        [weak_impl, dev_raw](ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool* pool, IInspectable*) -> HRESULT {
            auto impl = weak_impl.lock();
            if (!impl || !pool) return S_OK;

            Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> frame;
            while (true) {
                Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> next;
                if (FAILED(pool->TryGetNextFrame(&next)) || !next) {
                    break;
                }
                if (frame) {
                    close_winrt_object(frame.Get());
                }
                frame = std::move(next);
            }
            if (!frame) {
                return S_OK;
            }
            const uint64_t arrival_qpc_us = query_qpc_us(impl->qpc_freq);

            FrameCallback direct_cb;
            bool is_active = false;
            {
                std::lock_guard<std::mutex> lk(impl->mu);
                is_active = impl->active;
                if (is_active) {
                    if (impl->callback) {
                        direct_cb = impl->callback;
                    } else {
                        std::swap(impl->pending_frame, frame);
                        impl->pending_arrival_qpc_us = arrival_qpc_us;
                        if (impl->frame_event) {
                            SetEvent(impl->frame_event);
                        }
                    }
                }
            }

            if (!is_active || !direct_cb) {
                if (frame) {
                    close_winrt_object(frame.Get());
                }
                return S_OK;
            }

            Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surface;
            if (SUCCEEDED(frame->get_Surface(&surface)) && surface) {
                Microsoft::WRL::ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
                if (SUCCEEDED(surface.As(&access)) && access) {
                    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
                    if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex) {
                        ABI::Windows::Graphics::SizeInt32 sz{};
                        ABI::Windows::Foundation::TimeSpan ts{};
                        frame->get_ContentSize(&sz);
                        frame->get_SystemRelativeTime(&ts);
                        uint32_t out_w = 0;
                        uint32_t out_h = 0;
                        if (ID3D11Texture2D* ready_tex = impl->prepare_texture(dev_raw, tex.Get(), sz, out_w, out_h)) {
                            uint64_t rel_us = ts.Duration > 0 ? static_cast<uint64_t>(ts.Duration / 10) : 0ULL;
                            CapturedFrame cf{
                                ready_tex,
                                rel_us,
                                arrival_qpc_us,
                                out_w,
                                out_h
                            };
                            direct_cb(cf);
                        }
                    }
                }
            }

            close_winrt_object(frame.Get());
            return S_OK;
        });

    throw_if_failed(
        impl_->frame_pool->add_FrameArrived(handler.Get(), &impl_->frame_arrived_token),
        "add_FrameArrived failed");
    impl_->has_token = true;

    throw_if_failed(
        impl_->frame_pool->CreateCaptureSession(impl_->item.Get(), &impl_->session),
        "CreateCaptureSession failed");

    // Disable cursor capture so Windows keeps rendering the hardware cursor at native 120+ Hz
    Microsoft::WRL::ComPtr<IOfgGraphicsCaptureSession2> session2;
    if (SUCCEEDED(impl_->session.Get()->QueryInterface(__uuidof(IOfgGraphicsCaptureSession2), reinterpret_cast<void**>(session2.GetAddressOf())))) {
        session2->put_IsCursorCaptureEnabled(FALSE);
    }

    // Best-effort border suppression on Windows 11 / Build 20348+
    Microsoft::WRL::ComPtr<IOfgGraphicsCaptureSession3> session3;
    if (SUCCEEDED(impl_->session.Get()->QueryInterface(__uuidof(IOfgGraphicsCaptureSession3), reinterpret_cast<void**>(session3.GetAddressOf())))) {
        border_suppressed_ = SUCCEEDED(session3->put_IsBorderRequired(FALSE));
    }

    // Windows 11 24H2+ throttles WGC to one update per ~16.7 ms by default. That rounds up to whole
    // refreshes, so a 60 FPS game on a 144 Hz display is captured at only 48 FPS. Ask for 1 ms instead.
    Microsoft::WRL::ComPtr<IOfgGraphicsCaptureSession5> session5;
    if (SUCCEEDED(impl_->session.Get()->QueryInterface(__uuidof(IOfgGraphicsCaptureSession5), reinterpret_cast<void**>(session5.GetAddressOf())))) {
        ABI::Windows::Foundation::TimeSpan min_interval{};
        min_interval.Duration = 10000;  // 100 ns units
        session5->put_MinUpdateInterval(min_interval);
    }

    throw_if_failed(impl_->session->StartCapture(), "StartCapture failed");
}

bool WgcCapture::consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) {
    if (!impl_ || !consumer) return false;

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> frame;
    uint64_t arrival_qpc_us = 0;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (!impl_->active) return false;
        frame = std::move(impl_->pending_frame);
        arrival_qpc_us = impl_->pending_arrival_qpc_us;
        impl_->pending_arrival_qpc_us = 0;
    }
    if (!frame) return false;

    bool consumed = false;
    bool needs_recreate = false;
    ABI::Windows::Graphics::SizeInt32 new_size{};

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surface;
    if (SUCCEEDED(frame->get_Surface(&surface)) && surface) {
        Microsoft::WRL::ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
        if (SUCCEEDED(surface.As(&access)) && access) {
            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex) {
                ABI::Windows::Graphics::SizeInt32 sz{};
                ABI::Windows::Foundation::TimeSpan ts{};
                frame->get_ContentSize(&sz);
                frame->get_SystemRelativeTime(&ts);
                if (sz.Width > 0 && sz.Height > 0) {
                    if (sz.Width != impl_->pool_size.Width || sz.Height != impl_->pool_size.Height) {
                        ABI::Windows::Graphics::SizeInt32 item_size{};
                        if (impl_->item && SUCCEEDED(impl_->item->get_Size(&item_size)) &&
                            item_size.Width > 0 && item_size.Height > 0) {
                            if (item_size.Width != impl_->pool_size.Width || item_size.Height != impl_->pool_size.Height) {
                                needs_recreate = true;
                                new_size = item_size;
                            }
                        } else {
                            needs_recreate = true;
                            new_size = sz;
                        }
                    }
                    uint32_t out_w = 0;
                    uint32_t out_h = 0;
                    if (ID3D11Texture2D* ready_tex = impl_->prepare_texture(device_, tex.Get(), sz, out_w, out_h)) {
                        uint64_t rel_us = ts.Duration > 0 ? static_cast<uint64_t>(ts.Duration / 10) : 0ULL;
                        CapturedFrame cf{
                            ready_tex,
                            rel_us,
                            arrival_qpc_us,
                            out_w,
                            out_h
                        };
                        consumer(cf);
                        consumed = true;
                    }
                }
            }
        }
    }

    close_winrt_object(frame.Get());
    frame.Reset();

    if (needs_recreate && impl_->frame_pool && impl_->winrt_device) {
        impl_->pool_size = new_size;
        impl_->frame_pool->Recreate(
            impl_->winrt_device.Get(),
            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
            3,
            impl_->pool_size);
    }

    return consumed;
}

void WgcCapture::stop() {
    if (!impl_) return;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> leftover;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->active = false;
        impl_->callback = nullptr;
        impl_->pending_arrival_qpc_us = 0;
        leftover = std::move(impl_->pending_frame);
        if (impl_->frame_event) {
            ResetEvent(impl_->frame_event);
        }
    }
    if (leftover) {
        close_winrt_object(leftover.Get());
        leftover.Reset();
    }
    if (impl_->frame_pool && impl_->has_token) {
        impl_->frame_pool->remove_FrameArrived(impl_->frame_arrived_token);
        impl_->frame_arrived_token = {};
        impl_->has_token = false;
    }
    close_winrt_object(impl_->session.Get());
    close_winrt_object(impl_->frame_pool.Get());
    impl_->session.Reset();
    impl_->frame_pool.Reset();
    impl_->item.Reset();
    impl_->winrt_device.Reset();
    impl_->crop_tex.Reset();
    impl_->crop_w = 0;
    impl_->crop_h = 0;
    impl_->crop_fmt = DXGI_FORMAT_UNKNOWN;
    impl_->context.Reset();
    border_suppressed_ = false;
}

} // namespace ofg
