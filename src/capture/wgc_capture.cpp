#include "capture/wgc_capture.h"

#include "core/hr_check.h"

#include <roapi.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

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

void close_winrt_object(IUnknown* obj) {
    if (!obj) return;
    Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
    if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(&closable))) && closable) {
        closable->Close();
    }
}

} // namespace

struct WgcCapture::Impl {
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice> winrt_device;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem> item;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> frame_pool;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> session;
    ABI::Windows::Graphics::SizeInt32 pool_size{};
    EventRegistrationToken frame_arrived_token{};
    bool has_token = false;
    HANDLE frame_event = nullptr;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> pending_frame;
    FrameCallback callback;
    std::mutex mu;
};

WgcCapture::WgcCapture(ID3D11Device* device)
    : device_(device), impl_(std::make_shared<Impl>()) {
    impl_->frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

WgcCapture::~WgcCapture() {
    stop();
    if (impl_ && impl_->frame_event) {
        CloseHandle(impl_->frame_event);
        impl_->frame_event = nullptr;
    }
}

HANDLE WgcCapture::frame_event() const {
    return impl_ ? impl_->frame_event : nullptr;
}

void WgcCapture::start(HWND target_hwnd, FrameCallback on_frame) {
    stop();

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
        impl_->pending_frame.Reset();
    }
    if (impl_->frame_event) {
        ResetEvent(impl_->frame_event);
    }

    std::weak_ptr<Impl> weak_impl = impl_;
    auto handler = Microsoft::WRL::Callback<
        Microsoft::WRL::Implements<
            Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
            __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable,
            Microsoft::WRL::FtmBase>>(
        [weak_impl](ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool* pool, IInspectable*) -> HRESULT {
            auto impl = weak_impl.lock();
            if (!impl || !pool) return S_OK;
            Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> frame;
            if (FAILED(pool->TryGetNextFrame(&frame)) || !frame) {
                return S_OK;
            }

            FrameCallback direct_cb;
            {
                std::lock_guard<std::mutex> lk(impl->mu);
                if (impl->callback) {
                    direct_cb = impl->callback;
                } else {
                    std::swap(impl->pending_frame, frame);
                }
            }

            if (!direct_cb) {
                if (frame) {
                    close_winrt_object(frame.Get());
                }
                if (impl->frame_event) {
                    SetEvent(impl->frame_event);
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
                        uint64_t rel_us = ts.Duration > 0 ? static_cast<uint64_t>(ts.Duration / 10) : 0ULL;
                        CapturedFrame cf{
                            tex.Get(),
                            rel_us,
                            static_cast<uint32_t>(sz.Width),
                            static_cast<uint32_t>(sz.Height)
                        };
                        direct_cb(cf);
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

    throw_if_failed(impl_->session->StartCapture(), "StartCapture failed");
}

bool WgcCapture::consume_latest_frame(const std::function<void(const CapturedFrame&)>& consumer) {
    if (!impl_ || !consumer) return false;

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> frame;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        frame = std::move(impl_->pending_frame);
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
                        needs_recreate = true;
                        new_size = sz;
                    } else {
                        uint64_t rel_us = ts.Duration > 0 ? static_cast<uint64_t>(ts.Duration / 10) : 0ULL;
                        CapturedFrame cf{
                            tex.Get(),
                            rel_us,
                            static_cast<uint32_t>(sz.Width),
                            static_cast<uint32_t>(sz.Height)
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
        impl_->callback = nullptr;
        leftover = std::move(impl_->pending_frame);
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
    border_suppressed_ = false;
}

} // namespace ofg
