// Text on a solid background, drawn on the CPU and copied over a corner of the output.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <string>
#include <vector>

class Panel {
public:
    static constexpr int kColumns = 44, kRows = 22;

    ~Panel() { DeleteDC(dc_); }
    HRESULT create(ID3D12Device* device, UINT outputWidth, UINT outputHeight);
    void render(const std::wstring& text); // the GPU must not be reading the previous text
    void record(ID3D12GraphicsCommandList* list, ID3D12Resource* output) const; // R8G8B8A8, in the copy destination state

    UINT width() const { return width_; }
    UINT height() const { return height_; }
    const uint8_t* row(UINT y) const { return &pixels_[size_t(y) * pitch_]; }

private:
    HDC dc_ = nullptr;
    HFONT font_ = nullptr;
    HBITMAP image_ = nullptr;
    const uint8_t* bitmap_ = nullptr;
    uint8_t* mapped_ = nullptr;
    std::vector<uint8_t> pixels_; // same as mapped_, which is very slow to read
    UINT width_ = 0, height_ = 0, pitch_ = 0;
    int margin_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload_;
};
