#include "panel.h"
#include <algorithm>
#include <cstring>

HRESULT Panel::create(ID3D12Device* device, UINT outputWidth, UINT outputHeight) {
    const int size = std::clamp(int(outputHeight) / 60, 14, 36);
    DeleteDC(dc_); // a new output size starts over
    DeleteObject(font_);
    DeleteObject(image_);
    dc_ = CreateCompatibleDC(nullptr);
    font_ = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    TEXTMETRICW metrics{};
    if (!dc_ || !font_ || !SelectObject(dc_, font_) || !GetTextMetricsW(dc_, &metrics)) return E_FAIL;
    margin_ = size / 2;
    width_ = std::min(outputWidth, UINT(kColumns * metrics.tmAveCharWidth + 2 * margin_));
    height_ = std::min(outputHeight, UINT(kRows * metrics.tmHeight + 2 * margin_));
    pitch_ = (width_ * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);

    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, LONG(width_), -LONG(height_), 1, 32, BI_RGB};
    void* bits = nullptr;
    image_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!image_ || !SelectObject(dc_, image_)) return E_FAIL;
    bitmap_ = static_cast<const uint8_t*>(bits);
    SetTextColor(dc_, RGB(240, 240, 240));
    SetBkMode(dc_, TRANSPARENT);

    pixels_.resize(size_t(pitch_) * height_);
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_UPLOAD};
    const D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, UINT64(pitch_) * height_, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                   D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    const HRESULT hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload_));
    const D3D12_RANGE none{};
    return FAILED(hr) ? hr : upload_->Map(0, &none, reinterpret_cast<void**>(&mapped_));
}

void Panel::render(const std::wstring& text) {
    const RECT all{0, 0, LONG(width_), LONG(height_)};
    RECT inner{margin_, margin_, all.right - margin_, all.bottom - margin_};
    SetDCBrushColor(dc_, RGB(16, 16, 16));
    FillRect(dc_, &all, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    DrawTextW(dc_, text.c_str(), int(text.size()), &inner, DT_NOPREFIX);
    GdiFlush();
    for (UINT y = 0; y < height_; ++y) {
        const uint8_t* from = bitmap_ + size_t(y) * width_ * 4;
        uint8_t* to = &pixels_[size_t(y) * pitch_];
        for (UINT x = 0; x < width_; ++x, from += 4, to += 4) { to[0] = from[2]; to[1] = from[1]; to[2] = from[0]; to[3] = 255; }
    }
    memcpy(mapped_, pixels_.data(), pixels_.size());
}

void Panel::record(ID3D12GraphicsCommandList* list, ID3D12Resource* output) const {
    const D3D12_TEXTURE_COPY_LOCATION to{output, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION from{upload_.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, width_, height_, 1, pitch_};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
}
