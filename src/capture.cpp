#include "capture.h"
#include <d3d11_4.h>
#include <dwmapi.h>
#include <unknwn.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <atomic>

using winrt::check_hresult;
using winrt::com_ptr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

struct WindowCapture::State {
    com_ptr<ID3D11Device5> device;
    com_ptr<ID3D11DeviceContext4> context;
    com_ptr<ID3D11Texture2D> shared;
    com_ptr<ID3D11Fence> fence;
    com_ptr<ID3D12Resource> texture;
    com_ptr<ID3D12Fence> fence12;
    UINT64 value = 0;
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::SizeInt32 size{};
    winrt::handle arrived{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> closed = false;
    RECT picture{};
    std::atomic<int64_t> delivered = 0;
    uint64_t skipped = 0;
};

WindowCapture::WindowCapture() : s(std::make_unique<State>()) {}

WindowCapture::~WindowCapture() {
    try {
        if (s->session) s->session.Close();
        if (s->pool) s->pool.Close();
    } catch (const winrt::hresult_error&) {} // the target may already be gone
}

void WindowCapture::open(HWND window, IDXGIAdapter* adapter, ID3D12Device* device) {
    com_ptr<ID3D11Device> base;
    com_ptr<ID3D11DeviceContext> baseContext;
    check_hresult(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                    D3D11_SDK_VERSION, base.put(), nullptr, baseContext.put()));
    s->device = base.as<ID3D11Device5>();
    s->context = baseContext.as<ID3D11DeviceContext4>();
    com_ptr<::IInspectable> inspectable;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(base.as<IDXGIDevice>().get(), inspectable.put()));
    const auto runtimeDevice = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();

    const auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    check_hresult(interop->CreateForWindow(window, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s->item)));
    s->size = s->item.Size();

    // The capture covers the whole window. Keep only the client area.
    RECT frame{}, client{};
    POINT origin{};
    check_hresult(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof frame));
    winrt::check_bool(GetClientRect(window, &client));
    winrt::check_bool(ClientToScreen(window, &origin));
    s->picture.left = std::max(0L, origin.x - frame.left);
    s->picture.top = std::max(0L, origin.y - frame.top);
    s->picture.right = std::min<LONG>(s->size.Width, s->picture.left + client.right);
    s->picture.bottom = std::min<LONG>(s->size.Height, s->picture.top + client.bottom);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(s->size.Width);
    desc.Height = UINT(s->size.Height);
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    check_hresult(s->device->CreateTexture2D(&desc, nullptr, s->shared.put()));
    winrt::handle handle;
    check_hresult(s->shared.as<IDXGIResource1>()->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle.put()));
    check_hresult(device->OpenSharedHandle(handle.get(), IID_PPV_ARGS(s->texture.put())));
    check_hresult(s->device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(s->fence.put())));
    winrt::handle fenceHandle;
    check_hresult(s->fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, fenceHandle.put()));
    check_hresult(device->OpenSharedHandle(fenceHandle.get(), IID_PPV_ARGS(s->fence12.put())));

    s->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(runtimeDevice, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, s->size);
    s->session = s->pool.CreateCaptureSession(s->item);
    s->session.IsCursorCaptureEnabled(false);
    // The system's capture border stays on: turning it off needs the user's consent and a packaged app.
    if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval"))
        s->session.MinUpdateInterval(std::chrono::milliseconds(1)); // the default can limit the rate
    State* state = s.get();
    s->pool.FrameArrived([state](auto&&, auto&&) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        state->delivered = now.QuadPart;
        SetEvent(state->arrived.get());
    });
    s->item.Closed([state](auto&&, auto&&) { state->closed = true; SetEvent(state->arrived.get()); });
    s->session.StartCapture();
}

WindowCapture::Status WindowCapture::acquire(DWORD timeoutMs, ID3D12CommandQueue* queue) {
    WaitForSingleObject(s->arrived.get(), timeoutMs);
    if (s->closed) return Status::Closed;
    wgc::Direct3D11CaptureFrame frame{nullptr};
    while (auto next = s->pool.TryGetNextFrame()) { // newest only, older ones would add delay
        if (frame) ++s->skipped;
        frame = next;
    }
    if (!frame) return Status::None;
    if (frame.ContentSize() != s->size) return Status::Resized;
    com_ptr<ID3D11Texture2D> from;
    check_hresult(frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()->GetInterface(IID_PPV_ARGS(from.put())));
    s->context->CopyResource(s->shared.get(), from.get());
    check_hresult(s->context->Signal(s->fence.get(), ++s->value));
    s->context->Flush();
    check_hresult(queue->Wait(s->fence12.get(), s->value));
    return Status::Frame;
}

ID3D12Resource* WindowCapture::texture() const { return s->texture.get(); }
int64_t WindowCapture::delivered() const { return s->delivered; }
uint64_t WindowCapture::skipped() const { return s->skipped; }
RECT WindowCapture::picture() const { return s->picture; }
