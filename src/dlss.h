// Direct NGX DLSS Frame Generation plus Reflex. See docs/integration.md.
#pragma once
#include <d3d12.h>
#include <DirectXMath.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Capability {
    bool supported = false;
    std::optional<uint32_t> maxCount;
    std::vector<std::string> report;
};

struct Camera {
    DirectX::XMFLOAT4X4 viewToClip, clipToView; // row vectors, unjittered
    float nearZ, farZ, fov, aspect;
};

struct EvalInputs {
    ID3D12Resource *color, *depth, *motion, *output, *disable;
    uint32_t count, index;
    bool reset;
};

enum class Marker { SimulationStart, SimulationEnd, SubmitStart, SubmitEnd, PresentStart, PresentEnd, Input };

namespace dlss {
Capability init(ID3D12Device* device, const wchar_t* dataPath, bool hags);
bool create(ID3D12GraphicsCommandList* list, uint32_t width, uint32_t height, DXGI_FORMAT format);
void release(); // the feature only, so that create() can use another size. The GPU must be idle.
bool evaluate(ID3D12GraphicsCommandList* list, const EvalInputs& in, const Camera& camera);
bool sleep();
bool lowLatencyOn(); // meaningful only after about a hundred presents
bool mark(Marker marker, uint64_t frame);
void shutdown(); // the GPU must be idle
}
