// Estimates motion between consecutive pictures for Window mode. See docs/plan.md.
// Coarse-to-fine block matching on luma, then a per-pixel choice among nearby block vectors.
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

struct MotionStats {
    uint32_t changed;  // pixels that differ from the previous picture at the same place
    uint32_t residual; // summed luma error after motion, 0-255 per sample
    uint32_t samples;
    bool repeated() const { return !changed; }
    // shortcut: one global threshold, dark or low-contrast cuts can pass. Tune it if real games show morphing cuts.
    bool cut() const { return residual > uint64_t(samples) * 20; }
};

class MotionEstimator {
public:
    HRESULT create(ID3D12Device* device, UINT width, UINT height);
    // input: readable by compute. (left, top): where the picture starts inside it.
    // color: optional RGBA8 copy of the picture. motion: RG float, current to previous, in pixels.
    // color and motion must be in the UNORDERED_ACCESS state.
    void record(ID3D12GraphicsCommandList* list, ID3D12Resource* input, UINT left, UINT top, ID3D12Resource* color, ID3D12Resource* motion);
    HRESULT stats(MotionStats& out); // after the recorded list has finished
    void accept() { current ^= 1; }  // the picture just recorded becomes the previous one

private:
    static constexpr int kLevels = 6, kSlots = 6, kPasses = 2 * kLevels + 1;
    using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;
    enum Shader { Ingest, Shrink, Match, Resolve, ShaderCount };

    void dispatch(ID3D12GraphicsCommandList* list, Shader shader, const uint32_t (&constants)[8], ID3D12Resource* const (&srv)[3],
                  ID3D12Resource* const (&uav)[3], UINT width, UINT height);

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelines[ShaderCount];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    Resource luma[2][kLevels], vectors[kLevels], counters, zero, readback;
    UINT width = 0, height = 0, pass = 0;
    int current = 0;
};
