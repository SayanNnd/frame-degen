// Captures one window with Windows Graphics Capture and hands its frames to D3D12.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi.h>
#include <memory>

class WindowCapture {
public:
    enum class Status { Frame, None, Closed, Resized };

    WindowCapture();
    ~WindowCapture();
    // Can be called again, for the same window after a change or for another one.
    // Throws winrt::hresult_error on failure, as does acquire(). The adapter must be the one behind the D3D12 device.
    void open(HWND window, IDXGIAdapter* adapter, ID3D12Device* device);
    // Waits for a new frame and makes the queue wait for its copy. The texture is reused, so finish with it before the next call.
    Status acquire(DWORD timeoutMs, ID3D12CommandQueue* queue);
    ID3D12Resource* texture() const;
    // Performance counter when Windows delivered the newest frame. Its own timestamp is a planned display time, often in the future.
    int64_t delivered() const;
    uint64_t skipped() const; // older frames dropped by acquire(). Windows does not report frames it dropped itself.
    bool changed() const; // the window's picture no longer has the place and size that open() found
    RECT picture() const; // the client area inside texture()

private:
    void close();
    struct State;
    std::unique_ptr<State> s;
};
