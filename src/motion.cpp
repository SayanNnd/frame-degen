#include "motion.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
constexpr UINT kCell = 4; // one vector per 4x4 pixels of its level

const char kShaders[] = R"(
cbuffer Constants : register(b0) {
    uint2 size;    // Ingest, Resolve: picture. Shrink: target. Match: this level.
    uint2 origin;  // Ingest: where the picture starts. Match: x is picture pixels per level pixel
    int radius;    // Match: search distance around the best guess
    int wide;      // Match: search distance around no motion
    uint parent;   // Match: a coarser level exists
    uint finest;   // Match: add the sub-pixel step
};
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2); // vector, then how much texture it was measured from
SamplerState bilinear : register(s0);

#ifdef INGEST
RWTexture2D<unorm float4> colorOut : register(u0);
RWTexture2D<float> lumaOut : register(u1);
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    if (any(id >= size)) return;
    const float3 c = t0[id + origin].rgb;
    colorOut[id] = float4(c, 1);
    lumaOut[id] = dot(c, float3(0.2126, 0.7152, 0.0722));
}
#endif

#ifdef SHRINK
RWTexture2D<float> lumaOut : register(u0);
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    if (any(id >= size)) return;
    uint2 from;
    t0.GetDimensions(from.x, from.y);
    float sum = 0;
    for (uint i = 0; i < 4; ++i) sum += t0[min(id * 2 + uint2(i & 1, i >> 1), from - 1)].r;
    lumaOut[id] = sum / 4;
}
#endif

#ifdef MATCH
RWTexture2D<float4> vectorOut : register(u0);
static float block[64];
static int2 corner;
static float2 guess;
static const float kShort = 0.001;

float cost(int2 v) {
    float sum = 0;
    [loop] for (int i = 0; i < 64; ++i)
        sum += abs(block[i] - t1[clamp(corner + int2(i & 7, i >> 3) + v, 0, int2(size) - 1)].r);
    return sum / 64;
}
static bool started = false;
void attempt(int2 v, inout float2 best, inout float lowest) {
    if (started && (all(v == int2(guess)) || all(v == int2(best)))) return; // measured before, cannot win
    started = true;
    // Prefer the neighbourhood's motion where the picture gives no reason to differ. Coarse levels also prefer
    // short vectors, because a repeated pattern or a plain bar fits in many places.
    const float c = cost(v) + 0.0004 * length(v - guess) + (wide ? kShort * origin.x * length(v) : 0);
    if (c < lowest) { lowest = c; best = v; }
}
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    if (any(id * 4 >= size)) return;
    corner = int2(id * 4) - 2;
    [loop] for (int i = 0; i < 64; ++i) block[i] = t0[clamp(corner + int2(i & 7, i >> 3), 0, int2(size) - 1)].r;
    int2 grid = 1;
    if (parent) t2.GetDimensions(grid.x, grid.y);
    guess = 0;
    if (parent) {
        // The coarser vector that agrees best with its neighbours, trusting textured ones most.
        // This carries motion from edges into flat areas without averaging two motions together.
        const int side = finest ? 3 : 5, count = side * side; // the finest level has the most vectors and gains least
        float3 near[25];
        int k, m;
        [loop] for (k = 0; k < count; ++k) near[k] = t2[clamp(int2(id / 2) + int2(k % side, k / side) - side / 2, 0, grid - 1)].xyz * float3(2, 2, 1);
        float least = 1e9;
        [loop] for (k = 0; k < count; ++k) {
            const int2 away = abs(int2(k % side, k / side) - side / 2);
            float sum = 0.001 * (away.x + away.y);
            [loop] for (m = 0; m < count; ++m) sum += (near[m].z + 0.001) * min(length(near[k].xy - near[m].xy), 4);
            if (sum < least) { least = sum; guess = round(near[k].xy); }
        }
    }
    float2 best = guess;
    float lowest = 1e9;
    attempt(int2(guess), best, lowest);
    attempt(0, best, lowest);
    if (parent) {
        [loop] for (int n = 0; n < 9; ++n)
            attempt(int2(round(t2[clamp(int2(id / 2) + int2(n % 3, n / 3) - 1, 0, grid - 1)].xy * 2)), best, lowest);
    }
    int x, y;
    [loop] for (y = -wide; y <= wide; ++y)
        [loop] for (x = -wide; x <= wide; ++x) attempt(int2(x, y), best, lowest);
    const int2 center = int2(best);
    [loop] for (y = -radius; y <= radius; ++y)
        [loop] for (x = -radius; x <= radius; ++x) attempt(center + int2(x, y), best, lowest);
    if (finest) {
        const int2 v = int2(best);
        const float here = cost(v);
        const float4 around = float4(cost(v - int2(1, 0)), cost(v + int2(1, 0)), cost(v - int2(0, 1)), cost(v + int2(0, 1)));
        const float2 curve = around.xz + around.yw - 2 * here;
        // Only at a real minimum. Flat areas keep whole pixels.
        if (curve.x > 0.004 && here <= min(around.x, around.y)) best.x += 0.5 * (around.x - around.y) / curve.x;
        if (curve.y > 0.004 && here <= min(around.z, around.w)) best.y += 0.5 * (around.z - around.w) / curve.y;
    }
    float detail = 0;
    for (int j = 0; j < 63; ++j) detail += (j & 7) < 7 ? abs(block[j] - block[j + 1]) : 0;
    for (int l = 0; l < 56; ++l) detail += abs(block[l] - block[l + 8]);
    vectorOut[id] = float4(best, detail / 112, 0);
}
#endif

#ifdef RESOLVE
RWTexture2D<float2> motionOut : register(u0);
RWByteAddressBuffer counters : register(u1);
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
    if (any(id >= size)) return;
    int2 grid;
    t2.GetDimensions(grid.x, grid.y);
    float here[9];
    int i;
    for (i = 0; i < 9; ++i) here[i] = t0[clamp(int2(id) + int2(i % 3, i / 3) - 1, 0, int2(size) - 1)].r;
    const float2 own = t2[id / 4].xy;
    float2 best = 0;
    float lowest = 1e9, error = 0;
    [loop] for (int n = 0; n < 9; ++n) {
        const int2 step = int2(n % 3, n / 3) - 1;
        const float2 v = t2[clamp(int2(id / 4) + step, 0, grid - 1)].xy;
        if (any(step != 0) && all(v == own)) continue; // costs more than the same vector in this cell
        float sum = 0, middle = 0;
        [loop] for (i = 0; i < 9; ++i) {
            const float2 at = (float2(id) + float2(i % 3, i / 3) - 0.5 + v) / size;
            const float d = abs(here[i] - t1.SampleLevel(bilinear, at, 0).r);
            sum += d;
            if (i == 4) middle = d;
        }
        sum += any(step != 0) ? 0.01 : 0;
        if (sum < lowest) { lowest = sum; best = v; error = middle; }
    }
    motionOut[id] = best;
    if (abs(here[4] - t1[id].r) > 0.001) counters.InterlockedAdd(0, 1);
    if (all((id & 7) == 0)) { counters.InterlockedAdd(4, uint(error * 255 + 0.5)); counters.InterlockedAdd(8, 1); }
}
#endif
)";

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}

#define TRY(...) if (const HRESULT hr = (__VA_ARGS__); FAILED(hr)) return hr

HRESULT MotionEstimator::create(ID3D12Device* d, UINT w, UINT h) {
    device = d;
    width = w;
    height = h;

    D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 3}};
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.Num32BitValues = 8;
    parameters[1].DescriptorTable = {2, ranges};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    const D3D12_ROOT_SIGNATURE_DESC signature{2, parameters, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    Microsoft::WRL::ComPtr<ID3DBlob> blob, errors;
    TRY(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
    TRY(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));

    static constexpr const char* names[ShaderCount] = {"INGEST", "SHRINK", "MATCH", "RESOLVE"};
    for (int i = 0; i < ShaderCount; ++i) {
        const D3D_SHADER_MACRO defines[] = {{names[i], "1"}, {}};
        const HRESULT compiled = D3DCompile(kShaders, sizeof kShaders - 1, names[i], defines, nullptr, "main", "cs_5_0",
                                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
        if (FAILED(compiled)) {
            if (errors) fprintf(stderr, "%s\n", static_cast<const char*>(errors->GetBufferPointer()));
            return compiled;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.CS = {blob->GetBufferPointer(), blob->GetBufferSize()};
        TRY(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipelines[i])));
    }

    const D3D12_DESCRIPTOR_HEAP_DESC heapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kPasses * kSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    TRY(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)));

    auto make = [&](Resource& r, D3D12_HEAP_TYPE type, D3D12_RESOURCE_DIMENSION dimension, UINT64 x, UINT y, DXGI_FORMAT format,
                    D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        const D3D12_HEAP_PROPERTIES properties{type};
        const bool isBuffer = dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
        const D3D12_RESOURCE_DESC desc{dimension, 0, x, y, 1, 1, format, {1, 0},
                                       isBuffer ? D3D12_TEXTURE_LAYOUT_ROW_MAJOR : D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
        return device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r));
    };
    const auto tex = D3D12_RESOURCE_DIMENSION_TEXTURE2D, buf = D3D12_RESOURCE_DIMENSION_BUFFER;
    const auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, none = D3D12_RESOURCE_FLAG_NONE;
    for (int level = 0; level < kLevels; ++level) {
        const UINT x = std::max(1u, w >> level), y = std::max(1u, h >> level);
        for (auto& pyramid : luma) TRY(make(pyramid[level], D3D12_HEAP_TYPE_DEFAULT, tex, x, y, DXGI_FORMAT_R16_FLOAT, uav, kRead));
        TRY(make(vectors[level], D3D12_HEAP_TYPE_DEFAULT, tex, (x + kCell - 1) / kCell, (y + kCell - 1) / kCell, DXGI_FORMAT_R16G16B16A16_FLOAT, uav, kRead));
    }
    TRY(make(counters, D3D12_HEAP_TYPE_DEFAULT, buf, sizeof(MotionStats), 1, DXGI_FORMAT_UNKNOWN, uav, D3D12_RESOURCE_STATE_COMMON));
    TRY(make(zero, D3D12_HEAP_TYPE_UPLOAD, buf, sizeof(MotionStats), 1, DXGI_FORMAT_UNKNOWN, none, D3D12_RESOURCE_STATE_GENERIC_READ)); // starts zeroed
    TRY(make(readback, D3D12_HEAP_TYPE_READBACK, buf, sizeof(MotionStats), 1, DXGI_FORMAT_UNKNOWN, none, D3D12_RESOURCE_STATE_COPY_DEST));
    return S_OK;
}

void MotionEstimator::dispatch(ID3D12GraphicsCommandList* list, Shader shader, const uint32_t (&constants)[8],
                               ID3D12Resource* const (&srv)[3], ID3D12Resource* const (&uav)[3], UINT w, UINT h) {
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(step) * kSlots * pass;
    gpu.ptr += UINT64(step) * kSlots * pass++;
    for (ID3D12Resource* r : srv) {
        D3D12_SHADER_RESOURCE_VIEW_DESC empty{DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, {}};
        empty.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(r, r ? nullptr : &empty, cpu);
        cpu.ptr += step;
    }
    for (ID3D12Resource* r : uav) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_UAV_DIMENSION_TEXTURE2D, {}}; // no resource: writes are dropped
        const bool raw = r && r == counters.Get();
        if (raw) {
            desc = {DXGI_FORMAT_R32_TYPELESS, D3D12_UAV_DIMENSION_BUFFER, {}};
            desc.Buffer.NumElements = sizeof(MotionStats) / 4;
            desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        }
        device->CreateUnorderedAccessView(r, nullptr, r && !raw ? nullptr : &desc, cpu);
        cpu.ptr += step;
    }
    list->SetPipelineState(pipelines[shader].Get());
    list->SetComputeRoot32BitConstants(0, 8, constants, 0);
    list->SetComputeRootDescriptorTable(1, gpu);
    list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
}

void MotionEstimator::record(ID3D12GraphicsCommandList* list, ID3D12Resource* input, UINT left, UINT top, ID3D12Resource* color,
                             ID3D12Resource* motion) {
    auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        const auto b = transition(r, before, after);
        list->ResourceBarrier(1, &b);
    };
    pass = 0;
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    auto &now = luma[current], &before = luma[current ^ 1];

    barrier(counters.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(counters.Get(), 0, zero.Get(), 0, sizeof(MotionStats));
    barrier(counters.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kWrite);

    barrier(now[0].Get(), kRead, kWrite);
    dispatch(list, Ingest, {width, height, left, top}, {input, nullptr, nullptr}, {color, now[0].Get(), nullptr}, width, height);
    barrier(now[0].Get(), kWrite, kRead);
    for (int level = 1; level < kLevels; ++level) {
        const auto desc = now[level]->GetDesc();
        barrier(now[level].Get(), kRead, kWrite);
        dispatch(list, Shrink, {UINT(desc.Width), desc.Height}, {now[level - 1].Get(), nullptr, nullptr}, {now[level].Get(), nullptr, nullptr},
                 UINT(desc.Width), desc.Height);
        barrier(now[level].Get(), kWrite, kRead);
    }
    for (int level = kLevels - 1; level >= 0; --level) {
        const auto desc = now[level]->GetDesc(), grid = vectors[level]->GetDesc();
        const bool coarsest = level == kLevels - 1;
        // The wide search on coarse levels finds small fast objects that the level above averaged away.
        // Its reach is 8 px at 1/32 scale, 256 px of the picture.
        const uint32_t wide = level >= 3 ? 8 : 0, radius = level ? 2 : 1;
        barrier(vectors[level].Get(), kRead, kWrite);
        dispatch(list, Match, {UINT(desc.Width), desc.Height, 1u << level, 0, radius, wide, !coarsest, level == 0},
                 {now[level].Get(), before[level].Get(), coarsest ? nullptr : vectors[level + 1].Get()},
                 {vectors[level].Get(), nullptr, nullptr}, UINT(grid.Width), grid.Height);
        barrier(vectors[level].Get(), kWrite, kRead);
    }
    dispatch(list, Resolve, {width, height}, {now[0].Get(), before[0].Get(), vectors[0].Get()}, {motion, counters.Get(), nullptr}, width, height);
    barrier(counters.Get(), kWrite, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback.Get(), 0, counters.Get(), 0, sizeof(MotionStats));
    barrier(counters.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}

HRESULT MotionEstimator::stats(MotionStats& out) {
    void* mapped = nullptr;
    const D3D12_RANGE range{0, sizeof out}, none{};
    TRY(readback->Map(0, &range, &mapped));
    memcpy(&out, mapped, sizeof out);
    readback->Unmap(0, &none);
    return S_OK;
}
