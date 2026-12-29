// Frame Degen lab: renders a moving object offscreen and shows only verified intermediate images.
// First milestone of docs/README.md: 2x, fixed 1080p SDR, blocking reference path.
#include <windows.h>
#include <conio.h>
#include <d3d12.h>
#include <winternl.h> // NTSTATUS for d3dkmthk.h
#include <d3dkmthk.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>

#include "dlss.h"
#include "policy.h"
#include "verify.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kWidth = 1920, kHeight = 1080, kPitch = kWidth * 4;
static_assert(kPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0);
constexpr UINT64 kImageBytes = UINT64(kPitch) * kHeight;
constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr int kSourceHz = 60, kStep = 60, kStartX = 150, kEndX = 1470, kObjectSize = 300, kObjectY = 390;
constexpr uint32_t kMode = 2; // docs/README.md: prove 2x before enabling the other multipliers
constexpr DWORD kGpuTimeoutMs = 5000;
constexpr float kNear = 0.1f, kFar = 100, kObjectZ = 10, kBackgroundZ = 50;

struct Options {
    bool synthetic = false, warp = false, debug = false, capability = false, show = false;
    uint64_t verify = 0;
    std::wstring trace;
    bool windowed() const { return !verify || show; } // automated runs never put a window on screen
};

// The GPU may still own resources after a failure, so nothing is released: the process just ends.
[[noreturn]] void fatal(const char* what, HRESULT hr);

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) fatal(what, hr);
}

struct Controls {
    bool on = true, paused = false, focusLost = false, minimized = false, cut = false, surfaceLost = false, quit = false;
    bool automated = false; // --verify runs must not depend on who holds focus
} g_controls;
HWND g_window;

void fatal(const char* what, HRESULT hr) {
    if (g_window) ShowWindow(g_window, SW_HIDE);
    fprintf(stderr, "FATAL: %s (0x%08lX). Viewer closed.\n", what, hr);
    fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), 1);
    abort();
}

void onKey(int key) {
    switch (key) {
    case '0': g_controls.on = false; puts("Off, viewer hidden"); break;
    case '2': g_controls.on = true; puts("2x, up to 1 generated image per pair, originals hidden"); break;
    case 'p': g_controls.paused = !g_controls.paused; puts(g_controls.paused ? "Paused, holding" : "Resumed"); break;
    case 'c': g_controls.cut = true; puts("Forced cut"); break;
    case 'q': case 27: g_controls.quit = true; break;
    }
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_ERASEBKGND: return 1; // never paint a background
    case WM_CHAR: onKey(int(w)); return 0;
    case WM_CLOSE: g_controls.quit = true; return 0;
    case WM_ACTIVATEAPP: g_controls.focusLost = !w && !g_controls.automated; return 0;
    case WM_SIZE:
        g_controls.minimized = w == SIZE_MINIMIZED;
        if (g_controls.minimized) g_controls.surfaceLost = true;
        return 0;
    case WM_DISPLAYCHANGE: g_controls.surfaceLost = true; return 0;
    case WM_GETMINMAXINFO: { // keep the client area at 1080p even when the frame exceeds the desktop
        auto info = reinterpret_cast<MINMAXINFO*>(l);
        info->ptMaxTrackSize = {kWidth * 2, kHeight * 2};
        return 0;
    }
    }
    return DefWindowProcW(window, message, w, l);
}

bool hagsEnabled(LUID luid) {
    D3DKMT_OPENADAPTERFROMLUID open{};
    open.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&open) < 0) return false;
    D3DKMT_WDDM_2_7_CAPS caps{};
    D3DKMT_QUERYADAPTERINFO query{open.hAdapter, KMTQAITYPE_WDDM_2_7_CAPS, &caps, sizeof caps};
    bool enabled = D3DKMTQueryAdapterInfo(&query) >= 0 && caps.HwSchEnabled;
    D3DKMT_CLOSEADAPTER close{open.hAdapter};
    D3DKMTCloseAdapter(&close);
    return enabled;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}

D3D12_RESOURCE_BARRIER uavBarrier(ID3D12Resource* r) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    return b;
}

constexpr auto kShaderRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kCopySource = D3D12_RESOURCE_STATE_COPY_SOURCE;
constexpr auto kCopyDest = D3D12_RESOURCE_STATE_COPY_DEST;
constexpr auto kTarget = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr auto kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

// Object center from a stable interior row: the object is bright, both backgrounds are dark.
double objectCenter(const std::vector<uint8_t>& image) {
    const uint8_t* row = image.data() + size_t(kPitch) * (kObjectY + kObjectSize / 2);
    int first = -1, last = -1;
    for (int x = 0; x < int(kWidth); ++x)
        if (row[x * 4] > 128) { if (first < 0) first = x; last = x + 1; }
    return first < 0 ? -1 : (first + last) / 2.0;
}

class App {
public:
    explicit App(const Options& options) : opt(options) {}

    int run() {
        createDevice();
        Capability cap = capability();
        const uint32_t maxGen = policy::maxGenerated(cap.supported, cap.maxCount);
        printModes(maxGen);
        if (opt.capability) { dlss::shutdown(); return 0; }
        if (!opt.synthetic && !policy::modeAvailable(kMode, maxGen)) {
            dlss::shutdown();
            fputs("DLSS Frame Generation is unavailable, only Off is usable. No viewer was opened.\n"
                  "Use --synthetic to exercise the viewer path without DLSS.\n", stderr);
            return 2;
        }
        createResources();
        createViewer();
        openTrace();
        puts(opt.synthetic ? "SYNTHETIC test images, not DLSS." : "DLSS 2x: up to 1 generated image per pair, originals hidden.");
        if (!opt.synthetic) {
            beginList();
            if (!dlss::create(list.Get(), kWidth, kHeight, kColorFormat)) fatal("DLSS-FG feature creation failed", E_FAIL);
            submit();
        }
        puts("Controls: 0 Off, 2 2x, p pause, c cut, q quit");
        loop();
        ShowWindow(g_window, SW_HIDE);
        drain(); // Present queues work after the last submission
        dlss::shutdown();
        return report();
    }

private:
    Options opt;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<IDXGISwapChain3> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap, uavHeap, uavCpuHeap;
    ComPtr<ID3D12Resource> color, depth, motion, candidate, disable, disableUpload, disableReadback;
    ComPtr<ID3D12Resource> colorReadback, candidateReadback, viewerReadback;
    HANDLE fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fenceValue = 0;
    std::string manifest;
    FILE* trace = nullptr;

    policy::History history;
    uint64_t source = 0, shown = 0, held = 0;
    int objectX = kStartX;
    int scene = 0;
    bool revealed = false;
    std::vector<uint8_t> previousColor, currentColor, candidateImage, viewerImage;
    std::vector<verify::Sample> samples;
    std::atomic<size_t> validationErrors = 0;

    static void CALLBACK onValidation(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID,
                                      const char* text, void* count) {
        if (severity > D3D12_MESSAGE_SEVERITY_WARNING) return;
        ++*static_cast<std::atomic<size_t>*>(count);
        fprintf(stderr, "D3D12: %s\n", text);
    }

    // ---- Device and capability

    void createDevice() {
        if (opt.debug) {
            ComPtr<ID3D12Debug> debug;
            check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "D3D12 debug layer missing, install Graphics Tools");
            debug->EnableDebugLayer();
        }
        check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
        if (opt.warp) check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "EnumWarpAdapter");
        else check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)), "No adapter");
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
        if (opt.debug) {
            ComPtr<ID3D12InfoQueue1> info;
            check(device.As(&info), "ID3D12InfoQueue1");
            // The scene is drawn with rectangle clears, so there is no single optimized clear value.
            D3D12_MESSAGE_ID ignored[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
                                          D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE};
            D3D12_INFO_QUEUE_FILTER filter{};
            filter.DenyList.NumIDs = UINT(std::size(ignored));
            filter.DenyList.pIDList = ignored;
            check(info->AddStorageFilterEntries(&filter), "AddStorageFilterEntries");
            DWORD cookie = 0;
            check(info->RegisterMessageCallback(onValidation, D3D12_MESSAGE_CALLBACK_FLAG_NONE, &validationErrors, &cookie),
                  "RegisterMessageCallback");
        }
        D3D12_COMMAND_QUEUE_DESC desc{};
        check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
        check(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
        check(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "CreateCommandList");
        check(list->Close(), "Close");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
        if (!fenceEvent) fatal("CreateEvent", HRESULT_FROM_WIN32(GetLastError()));
    }

    Capability capability() {
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc), "GetDesc1");
        LARGE_INTEGER driver{};
        adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
        const bool hags = hagsEnabled(desc.AdapterLuid);
        char line[512];
        snprintf(line, sizeof line, "Adapter: %ls (vendor 0x%04X device 0x%04X), driver %u.%u.%u.%u\nHAGS: %s\n",
                 desc.Description, desc.VendorId, desc.DeviceId, HIWORD(driver.HighPart), LOWORD(driver.HighPart),
                 HIWORD(driver.LowPart), LOWORD(driver.LowPart), hags ? "enabled" : "disabled or not reported");
        manifest = line;
        manifest += opt.synthetic ? "Generator: SYNTHETIC, not DLSS\n" : "Generator: DLSS Frame Generation\n";

        Capability cap;
        if (!opt.synthetic) {
            PWSTR local = nullptr;
            check(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local), "LocalAppData");
            const std::filesystem::path data = std::filesystem::path(local) / "FrameDegen";
            CoTaskMemFree(local);
#ifdef FRAMEDEGEN_DLSS
            std::filesystem::create_directories(data);
#endif
            cap = dlss::init(device.Get(), data.c_str(), hags);
            for (const std::string& entry : cap.report) manifest += entry + "\n";
        }
        fputs(manifest.c_str(), stdout);
        return cap;
    }

    void printModes(uint32_t maxGen) {
        if (opt.synthetic) return;
        for (uint32_t m = policy::kMinMode; m <= policy::kMaxMode; ++m) {
            const char* why = "available to test, not verified for viewers";
            if (!maxGen) why = "disabled, a check above failed";
            else if (!policy::modeAvailable(m, maxGen)) why = "disabled, above the runtime maximum";
            else if (m != kMode) why = "disabled until 2x passes validation on this hardware";
            printf("%ux: %s\n", m, why);
        }
    }

    // ---- Resources

    ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, kWidth, kHeight, 1, 1, format, {1, 0},
                                 D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
        ComPtr<ID3D12Resource> r;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)), "Texture");
        return r;
    }

    ComPtr<ID3D12Resource> buffer(D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_STATES state,
                                  D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
        D3D12_HEAP_PROPERTIES heap{type};
        D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                 D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
        ComPtr<ID3D12Resource> r;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)), "Buffer");
        return r;
    }

    ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, bool visible = false) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        ComPtr<ID3D12DescriptorHeap> h;
        check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&h)), "DescriptorHeap");
        return h;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(i) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        return h;
    }

    void createResources() {
        color = texture(kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kShaderRead);
        motion = texture(DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kShaderRead);
        depth = texture(DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, kShaderRead);
        candidate = texture(kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kCopySource);
        disable = buffer(D3D12_HEAP_TYPE_DEFAULT, 4, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        disableReadback = buffer(D3D12_HEAP_TYPE_READBACK, 4, kCopyDest);
        disableUpload = buffer(D3D12_HEAP_TYPE_UPLOAD, 12, D3D12_RESOURCE_STATE_GENERIC_READ);
        // Offset 0: initial "disabled" pattern. Offsets 4 and 8: what the synthetic generator writes.
        const uint32_t words[3] = {0xFFFFFFFF, 0, 1};
        void* mapped = nullptr;
        check(disableUpload->Map(0, nullptr, &mapped), "Map upload");
        memcpy(mapped, words, sizeof words);
        disableUpload->Unmap(0, nullptr);

        rtvHeap = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3);
        dsvHeap = heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1);
        uavHeap = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, true);
        uavCpuHeap = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1);
        device->CreateRenderTargetView(color.Get(), nullptr, rtv(0));
        device->CreateRenderTargetView(motion.Get(), nullptr, rtv(1));
        device->CreateRenderTargetView(candidate.Get(), nullptr, rtv(2));
        D3D12_DEPTH_STENCIL_VIEW_DESC dsv{DXGI_FORMAT_D32_FLOAT, D3D12_DSV_DIMENSION_TEXTURE2D, D3D12_DSV_FLAG_NONE, {}};
        device->CreateDepthStencilView(depth.Get(), &dsv, dsvHeap->GetCPUDescriptorHandleForHeapStart());
        device->CreateUnorderedAccessView(candidate.Get(), nullptr, nullptr, uavHeap->GetCPUDescriptorHandleForHeapStart());
        device->CreateUnorderedAccessView(candidate.Get(), nullptr, nullptr, uavCpuHeap->GetCPUDescriptorHandleForHeapStart());

        if (opt.verify) {
            for (ComPtr<ID3D12Resource>& r : {std::ref(colorReadback), std::ref(candidateReadback), std::ref(viewerReadback)})
                r = buffer(D3D12_HEAP_TYPE_READBACK, kImageBytes, kCopyDest);
        }
    }

    // ---- Submission. Every submission is waited on, so one allocator and one slot are enough.

    void beginList() {
        check(allocator->Reset(), "Allocator reset");
        check(list->Reset(allocator.Get(), nullptr), "List reset");
    }

    void submit() {
        check(list->Close(), "Close");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        drain();
    }

    void drain() {
        check(queue->Signal(fence.Get(), ++fenceValue), "Signal");
        check(fence->SetEventOnCompletion(fenceValue, fenceEvent), "SetEventOnCompletion");
        if (WaitForSingleObject(fenceEvent, kGpuTimeoutMs) != WAIT_OBJECT_0) fatal("GPU timeout", HRESULT_FROM_WIN32(WAIT_TIMEOUT));
        check(device->GetDeviceRemovedReason(), "Device removed");
        const UINT64 done = fence->GetCompletedValue();
        if (done == UINT64_MAX || done < fenceValue) fatal("Fence did not complete", E_FAIL);
    }

    void read(ID3D12Resource* from, void* to, size_t size) {
        void* mapped = nullptr;
        const D3D12_RANGE range{0, size}, none{};
        check(from->Map(0, &range, &mapped), "Map readback");
        memcpy(to, mapped, size);
        from->Unmap(0, &none);
    }

    void copyImage(ID3D12Resource* from, ID3D12Resource* to) {
        D3D12_TEXTURE_COPY_LOCATION dst{to, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint.Footprint = {kColorFormat, kWidth, kHeight, 1, kPitch};
        D3D12_TEXTURE_COPY_LOCATION src{from, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    // ---- Scene. Axis-aligned flat geometry, so rectangle clears produce color, depth and motion.

    static D3D12_RECT objectRect(int x) { return {x, kObjectY, x + kObjectSize, kObjectY + kObjectSize}; }

    // NVIDIA driver 621.24 overruns its stack when one clear gets the whole checkerboard, so clear in small groups.
    void clearRects(D3D12_CPU_DESCRIPTOR_HANDLE target, const float (&tone)[4], const std::vector<D3D12_RECT>& rects) {
        for (size_t i = 0; i < rects.size(); i += 16)
            list->ClearRenderTargetView(target, tone, UINT(std::min<size_t>(16, rects.size() - i)), &rects[i]);
    }

    void drawColor(D3D12_CPU_DESCRIPTOR_HANDLE target, int x) {
        static const float palettes[2][2][4] = {{{0.05f, 0.10f, 0.30f, 1}, {0.10f, 0.20f, 0.40f, 1}},
                                                {{0.05f, 0.25f, 0.10f, 1}, {0.15f, 0.35f, 0.15f, 1}}};
        const auto& tones = palettes[scene & 1];
        list->ClearRenderTargetView(target, tones[0], 0, nullptr);
        std::vector<D3D12_RECT> rects;
        for (int ty = 0; ty < int(kHeight); ty += 120)
            for (int tx = (ty / 120 % 2) * 120; tx < int(kWidth); tx += 240) rects.push_back({tx, ty, tx + 120, ty + 120});
        clearRects(target, tones[1], rects);
        const float white[4] = {1, 1, 1, 1}, orange[4] = {1, 0.5f, 0, 1};
        const D3D12_RECT object = objectRect(x);
        list->ClearRenderTargetView(target, white, 1, &object);
        rects.clear();
        for (int s = 30; s < kObjectSize; s += 60) rects.push_back({x + s, kObjectY, x + s + 30, kObjectY + kObjectSize});
        clearRects(target, orange, rects);
    }

    void drawScene(bool reset) {
        const auto depthWrite = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        D3D12_RESOURCE_BARRIER in[] = {transition(color.Get(), kShaderRead, kTarget), transition(motion.Get(), kShaderRead, kTarget),
                                       transition(depth.Get(), kShaderRead, depthWrite)};
        list->ResourceBarrier(3, in);
        drawColor(rtv(0), objectX);
        const D3D12_RECT object = objectRect(objectX);
        const float still[4]{}, moving[4] = {-float(kStep), 0, 0, 0}; // current to previous, pixels
        list->ClearRenderTargetView(rtv(1), still, 0, nullptr);
        if (!reset) list->ClearRenderTargetView(rtv(1), moving, 1, &object);
        auto ndc = [](float z) { return kFar / (kFar - kNear) * (1 - kNear / z); };
        const auto dsv = dsvHeap->GetCPUDescriptorHandleForHeapStart();
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, ndc(kBackgroundZ), 0, 0, nullptr);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, ndc(kObjectZ), 0, 1, &object);
        D3D12_RESOURCE_BARRIER out[] = {transition(color.Get(), kTarget, kShaderRead), transition(motion.Get(), kTarget, kShaderRead),
                                        transition(depth.Get(), depthWrite, kShaderRead)};
        list->ResourceBarrier(3, out);
    }

    // ---- Generation

    // Stands in for NGX to test the viewer path. Mimics its contract: a midpoint with byte 0,
    // or a copy of the source with a nonzero byte. Faults repeat every 240 sources.
    bool synthesize(bool reset) {
        const uint64_t phase = source % 240;
        const bool gap = phase == 40 || (phase >= 60 && phase < 65);
        if (phase == 100) return false; // failed evaluation
        const bool copy = reset || gap;
        const auto state = copy ? kCopyDest : kTarget;
        D3D12_RESOURCE_BARRIER in[] = {transition(candidate.Get(), kUav, state), transition(color.Get(), kShaderRead, kCopySource)};
        list->ResourceBarrier(2, in);
        if (copy) list->CopyResource(candidate.Get(), color.Get());
        else drawColor(rtv(2), objectX - kStep / 2);
        D3D12_RESOURCE_BARRIER out[] = {transition(candidate.Get(), state, kUav), transition(color.Get(), kCopySource, kShaderRead)};
        list->ResourceBarrier(2, out);
        if (phase == 80) return true; // missing status write
        auto toCopy = transition(disable.Get(), kUav, kCopyDest);
        list->ResourceBarrier(1, &toCopy);
        list->CopyBufferRegion(disable.Get(), 0, disableUpload.Get(), copy ? 8 : 4, 4);
        auto toUav = transition(disable.Get(), kCopyDest, kUav);
        list->ResourceBarrier(1, &toUav);
        return true;
    }

    static Camera camera() {
        using namespace DirectX;
        Camera c{{}, {}, kNear, kFar, XM_PIDIV4, float(kWidth) / kHeight};
        const XMMATRIX m = XMMatrixPerspectiveFovLH(c.fov, c.aspect, c.nearZ, c.farZ);
        XMStoreFloat4x4(&c.viewToClip, m);
        XMStoreFloat4x4(&c.clipToView, XMMatrixInverse(nullptr, m));
        return c;
    }

    policy::Result generate(const policy::Batch& batch) {
        beginList();
        drawScene(batch.reset);

        // An unwritten status must read as "disabled" and an unwritten image must not look valid.
        auto toCopy = transition(disable.Get(), D3D12_RESOURCE_STATE_COMMON, kCopyDest);
        list->ResourceBarrier(1, &toCopy);
        list->CopyBufferRegion(disable.Get(), 0, disableUpload.Get(), 0, 4);
        D3D12_RESOURCE_BARRIER toUav[] = {transition(disable.Get(), kCopyDest, kUav), transition(candidate.Get(), kCopySource, kUav)};
        list->ResourceBarrier(2, toUav);
        ID3D12DescriptorHeap* heaps[] = {uavHeap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        const float black[4]{};
        list->ClearUnorderedAccessViewFloat(uavHeap->GetGPUDescriptorHandleForHeapStart(),
                                            uavCpuHeap->GetCPUDescriptorHandleForHeapStart(), candidate.Get(), black, 0, nullptr);
        D3D12_RESOURCE_BARRIER cleared[] = {uavBarrier(candidate.Get())};
        list->ResourceBarrier(1, cleared);

        policy::Result result{batch.source, batch.epoch, batch.serial, 1};
        if (opt.synthetic) result.evaluated = synthesize(batch.reset);
        else {
            static const Camera cam = camera();
            result.evaluated = dlss::evaluate(list.Get(), {color.Get(), depth.Get(), motion.Get(), candidate.Get(), disable.Get(),
                                                           kMode - 1, 1, batch.reset}, cam);
        }

        D3D12_RESOURCE_BARRIER done[] = {transition(disable.Get(), kUav, kCopySource), transition(candidate.Get(), kUav, kCopySource)};
        list->ResourceBarrier(2, done);
        list->CopyBufferRegion(disableReadback.Get(), 0, disable.Get(), 0, 4);
        if (opt.verify) {
            auto a = transition(color.Get(), kShaderRead, kCopySource), b = transition(color.Get(), kCopySource, kShaderRead);
            list->ResourceBarrier(1, &a);
            copyImage(color.Get(), colorReadback.Get());
            list->ResourceBarrier(1, &b);
            copyImage(candidate.Get(), candidateReadback.Get());
        }
        if (!opt.synthetic) mark(Marker::SubmitStart);
        submit(); // ends the process on timeout or device loss
        if (!opt.synthetic) mark(Marker::SubmitEnd);
        result.completed = true;
        read(disableReadback.Get(), &result.disable, 1);
        result.read = true;
        if (opt.verify) {
            std::swap(previousColor, currentColor);
            currentColor.resize(kImageBytes);
            candidateImage.resize(kImageBytes);
            read(colorReadback.Get(), currentColor.data(), kImageBytes);
            read(candidateReadback.Get(), candidateImage.data(), kImageBytes);
        }
        return result;
    }

    void mark(Marker m) {
        if (!dlss::mark(m, source)) fatal("Reflex latency marker failed", E_FAIL);
    }

    // ---- Viewer. present() is the only code that touches the swap chain and it takes only the candidate.

    void createViewer() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FrameDegenViewer";
        if (!RegisterClassW(&wc)) fatal("RegisterClass", HRESULT_FROM_WIN32(GetLastError()));
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT r{0, 0, kWidth, kHeight};
        AdjustWindowRect(&r, style, FALSE);
        g_window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName,
                                   opt.synthetic ? L"Frame Degen - SYNTHETIC TEST, NOT DLSS" : L"Frame Degen",
                                   style, 0, 0, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
        if (!g_window) fatal("CreateWindow", HRESULT_FROM_WIN32(GetLastError()));
        cloak(true);

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.Format = kColorFormat;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> created;
        check(factory->CreateSwapChainForHwnd(queue.Get(), g_window, &desc, nullptr, nullptr, &created), "CreateSwapChain");
        check(created.As(&swapChain), "IDXGISwapChain3");
        check(factory->MakeWindowAssociation(g_window, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
    }

    // A cloaked window is composed but not displayed, so the first image is ready before it is revealed.
    static void cloak(bool on) {
        const BOOL value = on;
        check(DwmSetWindowAttribute(g_window, DWMWA_CLOAK, &value, sizeof value), "Cloak");
    }

    void hide() {
        if (!revealed) return;
        if (opt.windowed()) cloak(true);
        revealed = false;
    }

    HRESULT present(verify::Sample* sample) {
        ComPtr<ID3D12Resource> back;
        check(swapChain->GetBuffer(swapChain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back)), "GetBuffer");
        beginList();
        auto in = transition(back.Get(), D3D12_RESOURCE_STATE_PRESENT, kCopyDest);
        list->ResourceBarrier(1, &in);
        list->CopyResource(back.Get(), candidate.Get());
        if (sample) {
            auto toRead = transition(back.Get(), kCopyDest, kCopySource);
            list->ResourceBarrier(1, &toRead);
            copyImage(back.Get(), viewerReadback.Get());
        }
        auto out = transition(back.Get(), sample ? kCopySource : kCopyDest, D3D12_RESOURCE_STATE_PRESENT);
        list->ResourceBarrier(1, &out);
        submit();
        if (sample) {
            viewerImage.resize(kImageBytes);
            read(viewerReadback.Get(), viewerImage.data(), kImageBytes);
            sample->index = 1;
            sample->matchesCandidate = viewerImage == candidateImage;
            sample->matchesPrevious = viewerImage == previousColor;
            sample->matchesCurrent = viewerImage == currentColor;
            sample->center = objectCenter(viewerImage);
        }
        if (!opt.synthetic) mark(Marker::PresentStart);
        if (!revealed && opt.windowed()) ShowWindow(g_window, IsWindowVisible(g_window) ? SW_SHOWNA : SW_SHOW); // still cloaked
        const HRESULT hr = swapChain->Present(1, 0);
        check(hr, "Present");
        if (!opt.synthetic) mark(Marker::PresentEnd);
        if (!revealed && opt.windowed()) {
            check(DwmFlush(), "DwmFlush");
            cloak(false);
        }
        revealed = true;
        if (!opt.synthetic && shown == 200 && !dlss::lowLatencyOn()) fatal("Reflex low latency did not engage", E_FAIL);
        return hr;
    }

    // ---- Main loop

    void openTrace() {
        if (opt.trace.empty()) return;
        if (_wfopen_s(&trace, opt.trace.c_str(), L"w") || !trace) fatal("Cannot open the trace file", E_FAIL);
        std::string line;
        for (char c : manifest) {
            if (line.empty()) line = "# ";
            line += c;
            if (c == '\n') { fputs(line.c_str(), trace); line.clear(); }
        }
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        fprintf(trace, "# qpc_hz %lld\nqpc,source,epoch,serial,mode,index,reset,evaluated,fence,disable,verdict,action,present_hr\n", hz.QuadPart);
    }

    static int64_t now() {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    }

    void pump() {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        while (!opt.verify && _kbhit()) onKey(_getch());
    }

    void loop() {
        g_controls.automated = opt.verify != 0;
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) fatal("CreateWaitableTimer", HRESULT_FROM_WIN32(GetLastError()));
        int64_t next = now();
        while (!g_controls.quit && (!opt.verify || source < opt.verify)) {
            // The source limiter runs even when nothing is presented, so holds cannot spin the loop.
            next = std::max(next + hz.QuadPart / kSourceHz, now() - hz.QuadPart / kSourceHz);
            if (const int64_t wait = next - now(); wait > 0) {
                LARGE_INTEGER due;
                due.QuadPart = -(wait * 10'000'000 / hz.QuadPart);
                if (due.QuadPart && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
            }
            if (!opt.synthetic && !dlss::sleep()) fatal("Reflex sleep failed", E_FAIL);
            pump();
            if (g_controls.surfaceLost || !g_controls.on) { hide(); history.invalidate(); g_controls.surfaceLost = false; }
            if (!g_controls.on || g_controls.paused || g_controls.focusLost || g_controls.minimized) {
                history.invalidate(); // hold, then require fresh history on return
                continue;
            }
            step();
        }
        CloseHandle(timer);
    }

    void step() {
        ++source;
        if (!opt.synthetic) { mark(Marker::SimulationStart); mark(Marker::Input); }
        const bool cut = source == 1 || g_controls.cut || objectX + kStep > kEndX;
        g_controls.cut = false;
        if (cut) { objectX = kStartX; ++scene; }
        else objectX += kStep;
        if (!opt.synthetic) mark(Marker::SimulationEnd);

        const policy::Batch batch = history.begin(source, kMode, cut);
        const policy::Result result = generate(batch);
        const policy::Verdict verdict = history.finish(batch, {result});

        verify::Sample sample{source, batch.epoch, kMode};
        sample.currentX = objectX + kObjectSize / 2.0;
        sample.previousX = sample.currentX - kStep;
        const bool admit = verdict == policy::Verdict::Admit && history.current(batch) && !g_controls.surfaceLost;
        HRESULT hr = S_OK;
        if (admit) { hr = present(opt.verify ? &sample : nullptr); ++shown; }
        else ++held;
        if (opt.verify) samples.push_back(sample);
        if (trace)
            fprintf(trace, "%lld,%llu,%llu,%llu,%u,1,%d,%d,%llu,%u,%s,%s,0x%08lX\n", now(), source, batch.epoch, batch.serial, batch.mode,
                    batch.reset, result.evaluated, fenceValue, result.disable, policy::name(verdict),
                    admit ? "present" : revealed ? "hold" : "hidden", hr);
    }

    int report() {
        if (trace) fclose(trace);
        printf("Source frames %llu, generated images presented %llu, held or hidden %llu\n", source, shown, held);
        size_t faults = 0;
        if (opt.verify) {
            // The longest planned gap is five rejected batches, plus a cut that may adjoin it.
            const auto found = verify::analyze(samples, 7);
            faults = found.size();
            for (const std::string& f : found) printf("FAULT %s\n", f.c_str());
            double worst = 0;
            for (const verify::Sample& s : samples)
                if (s.index) worst = std::max(worst, std::abs(s.center - (s.previousX + (s.currentX - s.previousX) * s.index / s.mode)));
            printf("Largest distance from the expected position: %.1f px of a %d px step\n", worst, kStep);
        }
        if (opt.debug) {
            printf("D3D12 validation errors and warnings: %zu\n", validationErrors.load());
            faults += validationErrors;
        }
        if (opt.verify)
            printf("%s: %s viewer path. Pixels were compared before Present, not on the display.\n", faults ? "FAIL" : "PASS",
                   opt.synthetic ? "SYNTHETIC (not DLSS)" : "DLSS 2x");
        return faults ? 1 : 0;
    }
};

const char* kUsage =
    "FrameDegen [options]\n"
    "  (none)          DLSS 2x viewer. Requires a DLSS build and supported NVIDIA hardware.\n"
    "  --capability    Print the adapter, driver and DLSS mode report, then exit.\n"
    "  --synthetic     Test the viewer path with synthetic images and injected faults. Not DLSS.\n"
    "  --warp          Use the software adapter.\n"
    "  --verify N      Run N source frames, compare pixels before Present, exit 1 on any fault.\n"
    "                  Runs without showing a window.\n"
    "  --show          Show the viewer window during --verify.\n"
    "  --trace FILE    Write a CSV line per source frame.\n"
    "  --debug-layer   Enable D3D12 validation and fail on its messages.\n";

bool parse(int argc, wchar_t** argv, Options& opt) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--synthetic") opt.synthetic = true;
        else if (arg == L"--warp") opt.warp = true;
        else if (arg == L"--debug-layer") opt.debug = true;
        else if (arg == L"--show") opt.show = true;
        else if (arg == L"--capability") opt.capability = true;
        else if (arg == L"--trace" && i + 1 < argc) opt.trace = argv[++i];
        else if (arg == L"--verify" && i + 1 < argc) {
            wchar_t* end = nullptr;
            const long n = wcstol(argv[++i], &end, 10);
            if (*end || n < 2) return false;
            opt.verify = uint64_t(n);
        } else return false;
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    Options opt;
    if (!parse(argc, argv, opt)) { fputs(kUsage, stderr); return 64; }
    setvbuf(stdout, nullptr, _IONBF, 0); // keep the report when a driver or runtime crashes the process
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    return App(opt).run();
}
