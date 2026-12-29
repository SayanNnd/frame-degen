// Frame Degen: takes source frames from the built-in lab scene or a captured window and shows only verified
// intermediate images. 2x, SDR, blocking reference path. See docs/README.md and docs/plan.md.
#include <windows.h>
#include <conio.h>
#include <d3d12.h>
#include <winternl.h> // NTSTATUS for d3dkmthk.h
#include <d3dkmthk.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <winrt/base.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "capture.h"
#include "dlss.h"
#include "meter.h"
#include "motion.h"
#include "panel.h"
#include "policy.h"
#include "verify.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kLabWidth = 1920, kLabHeight = 1080;
constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr int kSourceHz = 60, kStep = 60, kStartX = 150, kEndX = 1470, kObjectSize = 300, kObjectY = 390;
constexpr LONG kSmallest = 256; // window side in pixels
constexpr int kToggleKey = 1, kQuitKey = 2, kMeterKey = 3;
constexpr uint32_t kMode = 2; // docs/README.md: prove 2x before enabling the other multipliers
// With two CPU threads the software adapter needs over 5 s for one motion estimate.
constexpr DWORD kGpuTimeoutMs = 5000, kSoftwareTimeoutMs = 60000, kCaptureTimeoutMs = 5000;
constexpr float kNear = 0.1f, kFar = 100, kObjectZ = 10, kBackgroundZ = 50;

enum class Mode { Unset, Lab, Window, Injector };

struct Options {
    Mode mode = Mode::Unset;
    HWND target = nullptr; // Window mode
    std::wstring targetName;
    bool synthetic = false, warp = false, debug = false, capability = false, show = false, estimate = false, listWindows = false, meter = true;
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
    bool on = true, paused = false, focusLost = false, minimized = false, cut = false, surfaceLost = false, quit = false, meter = true;
    bool overlay = false;   // Window mode: the game keeps the focus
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
    case 'm': g_controls.meter = !g_controls.meter; puts(g_controls.meter ? "Meter on" : "Meter off"); break;
    case 'q': case 27: g_controls.quit = true; break;
    }
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_ERASEBKGND: return 1; // never paint a background
    case WM_CHAR: onKey(int(w)); return 0;
    case WM_CLOSE: g_controls.quit = true; return 0;
    case WM_ACTIVATEAPP: g_controls.focusLost = !w && !g_controls.automated && !g_controls.overlay; return 0;
    case WM_SIZE:
        g_controls.minimized = w == SIZE_MINIMIZED;
        if (g_controls.minimized) g_controls.surfaceLost = true;
        return 0;
    case WM_DISPLAYCHANGE: g_controls.surfaceLost = true; return 0;
    case WM_GETMINMAXINFO: { // keep the client area at 1080p even when the frame exceeds the desktop
        auto info = reinterpret_cast<MINMAXINFO*>(l);
        info->ptMaxTrackSize = {16384, 16384};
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
double objectCenter(const std::vector<uint8_t>& image, UINT width) {
    const size_t start = size_t(width) * 4 * (kObjectY + kObjectSize / 2);
    if (start + size_t(width) * 4 > image.size()) return -1;
    const uint8_t* row = image.data() + start;
    int first = -1, last = -1;
    for (int x = 0; x < int(width); ++x)
        if (row[x * 4] > 128) { if (first < 0) first = x; last = x + 1; }
    return first < 0 ? -1 : (first + last) / 2.0;
}

class App {
public:
    explicit App(const Options& options) : opt(options) { g_controls.meter = opt.meter; }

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
        if (windowMode()) openCapture();
        createResources();
        createViewer();
        openTrace();
        puts(opt.synthetic ? "SYNTHETIC test images, not DLSS." : "DLSS 2x: up to 1 generated image per pair, originals hidden.");
        createGenerator();
        if (windowMode()) puts("Input estimated from the captured picture: motion vectors. Depth is flat. The interface may smear.\n"
                               "Anywhere: Ctrl+Alt+F9 Off or 2x, Ctrl+Alt+F8 meter, Ctrl+Alt+F10 quit. In this console: 0, 2, p, c, m, q.");
        else puts("Controls: 0 Off, 2 2x, p pause, c cut, m meter, q quit");
        startMeter();
        windowMode() ? captureLoop() : loop();
        const double ended = seconds();
        ShowWindow(g_window, SW_HIDE);
        drain(); // Present queues work after the last submission
        dlss::shutdown();
        printf("Meter in the last %.0f s: real %s, AI %s, held %s per second. Counted over the whole %.1f s run: %.1f, %.1f, %.1f\n", meter::kWindow,
               meter::number(meters.real.rate(ended)).c_str(), meter::number(meters.ai.rate(ended)).c_str(), meter::number(meters.held.rate(ended)).c_str(),
               ended - started, double(source) / (ended - started), double(shown) / (ended - started), double(held) / (ended - started));
        return report();
    }

private:
    Options opt;
    UINT width = kLabWidth, height = kLabHeight;
    WindowCapture capture;
    MotionEstimator estimator;
    size_t motionChecked = 0, motionWrong = 0;
    int64_t busy = 0, slowest = 0, estimateTime = 0; // time per source in Window mode
    double checks = 0; // seconds spent on --verify comparisons, not needed in normal use
    uint64_t repeats = 0, timed = 0;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<IDXGISwapChain3> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap, uavHeap, uavCpuHeap;
    ComPtr<ID3D12Resource> color, depth, motion, candidate, kept, disable, disableUpload, disableReadback;
    ComPtr<ID3D12Resource> colorReadback, candidateReadback, viewerReadback, motionReadback;
    HANDLE fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fenceValue = 0;
    bool presenting = false; // the last copy to the viewer may still run
    std::string manifest;

    // Stats meter. Everything here is measured, anything unknown stays empty and shows as n/a.
    struct Frame { double began = 0; std::optional<double> delivered, capture, motion, dlss, present, process, delay, meter; } frame;
    struct Meters { meter::Rolling real, ai, held, capture, motion, dlss, present, process, delay, meter; } meters;
    double ticksPerSecond = 0, started = 0, panelTime = -1;
    uint64_t cuts = 0, rejected = 0, failed = 0;
    std::string lastHold = "none";
    std::wstring gpu;
    Panel panel;
    FILE* trace = nullptr;

    policy::History history;
    uint64_t source = 0, shown = 0, held = 0;
    int objectX = kStartX;
    int scene = 0;
    bool revealed = false, panelShown = false;
    double lastImage = 0, holdingSince = 0;
    uint64_t restarts = 0, repaints = 0, wrongRepaints = 0;
    std::vector<uint8_t> previousColor, currentColor, candidateImage, keptImage, viewerImage;
    std::vector<verify::Sample> samples;
    std::atomic<size_t> validationErrors = 0;

    static void CALLBACK onValidation(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID,
                                      const char* text, void* count) {
        if (severity > D3D12_MESSAGE_SEVERITY_WARNING) return;
        ++*static_cast<std::atomic<size_t>*>(count);
        fprintf(stderr, "D3D12: %s\n", text);
    }

    bool windowMode() const { return opt.mode == Mode::Window; }
    bool estimating() const { return opt.estimate || windowMode(); }
    UINT pitch() const { return (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1); }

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
        gpu = desc.Description;
        char line[512];
        snprintf(line, sizeof line, "Adapter: %ls (vendor 0x%04X device 0x%04X), driver %u.%u.%u.%u\nHAGS: %s\n",
                 desc.Description, desc.VendorId, desc.DeviceId, HIWORD(driver.HighPart), LOWORD(driver.HighPart),
                 HIWORD(driver.LowPart), LOWORD(driver.LowPart), hags ? "enabled" : "disabled or not reported");
        manifest = line;
        if (estimating()) manifest += "Motion: estimated from pictures. Depth: flat\n";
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
        D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, format, {1, 0},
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

    // Everything that depends on the size of the window. Returns false when the window or the user has gone.
    bool reopen() {
        hide();
        history.invalidate();
        RECT last{};
        for (int steady = 0; steady < 4; Sleep(50)) { // wait until the user stops dragging and the picture is usable
            pump();
            RECT client{};
            if (g_controls.quit || !IsWindow(opt.target)) return false;
            const bool usable = !IsIconic(opt.target) && GetClientRect(opt.target, &client) && client.right >= kSmallest && client.bottom >= kSmallest;
            steady = usable && EqualRect(&client, &last) ? steady + 1 : 0;
            last = client;
        }
        drain();
        dlss::release();
        openCapture();
        createResources();
        createGenerator();
        check(swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
        SetWindowPos(g_window, nullptr, 0, 0, int(width), int(height), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ++restarts;
        return true;
    }

    // Problems that Windows does not report as errors.
    void warnAboutDisplay() {
        QUERY_USER_NOTIFICATION_STATE state{};
        if (SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN)
            puts("The game seems to use exclusive fullscreen, which can hide the viewer. Choose borderless or windowed in the game.");
        ComPtr<IDXGIFactory1> fresh; // an old factory keeps old display settings
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fresh)))) return;
        const HMONITOR monitor = MonitorFromWindow(opt.target, MONITOR_DEFAULTTONEAREST);
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; SUCCEEDED(fresh->EnumAdapters1(i, a.ReleaseAndGetAddressOf())); ++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT j = 0; SUCCEEDED(a->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
                ComPtr<IDXGIOutput6> output6;
                DXGI_OUTPUT_DESC1 desc{};
                if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc)) && desc.Monitor == monitor &&
                    desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
                    puts("HDR is on for this display. Frame Degen shows SDR only, so colors can be wrong. Turn HDR off in Windows and in the game.");
            }
        }
    }

    void openCapture() {
        try { capture.open(opt.target, adapter.Get(), device.Get()); }
        catch (const winrt::hresult_error& e) { fatal("This window cannot be captured", e.code()); }
        const RECT r = capture.picture();
        if (r.right - r.left < kSmallest || r.bottom - r.top < kSmallest) fatal("The window's picture is smaller than 256x256 or minimized", E_INVALIDARG);
        width = UINT(r.right - r.left);
        height = UINT(r.bottom - r.top);
        printf("Capturing %ux%u\n", width, height);
    }

    void createGenerator() {
        if (opt.synthetic) return;
        beginList();
        if (!dlss::create(list.Get(), width, height, kColorFormat)) fatal("DLSS-FG feature creation failed", E_FAIL);
        submit();
    }

    void createResources() {
        const auto drawnAndComputed = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        color = texture(kColorFormat, drawnAndComputed, kShaderRead);
        motion = texture(DXGI_FORMAT_R32G32_FLOAT, drawnAndComputed, kShaderRead);
        depth = texture(DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, kShaderRead);
        candidate = texture(kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kCopySource);
        kept = texture(kColorFormat, D3D12_RESOURCE_FLAG_NONE, kCopySource);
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

        if (estimating()) {
            check(estimator.create(device.Get(), width, height), "Motion estimator");
            beginList(); // flat depth, never changed again
            auto in = transition(depth.Get(), kShaderRead, D3D12_RESOURCE_STATE_DEPTH_WRITE), out = transition(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kShaderRead);
            list->ResourceBarrier(1, &in);
            list->ClearDepthStencilView(dsvHeap->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, clipDepth(kObjectZ), 0, 0, nullptr);
            list->ResourceBarrier(1, &out);
            submit();
        }
        check(panel.create(device.Get(), width, height), "Stats panel");
        if (opt.verify) {
            motionReadback = buffer(D3D12_HEAP_TYPE_READBACK, kLabWidth * 8, kCopyDest);
            for (ComPtr<ID3D12Resource>& r : {std::ref(colorReadback), std::ref(candidateReadback), std::ref(viewerReadback)})
                r = buffer(D3D12_HEAP_TYPE_READBACK, UINT64(pitch()) * height, kCopyDest);
        }
    }

    // ---- Submission. Each one finishes before the next is recorded, so one allocator and one slot are enough.

    void beginList() {
        if (presenting) drain();
        check(allocator->Reset(), "Allocator reset");
        check(list->Reset(allocator.Get(), nullptr), "List reset");
    }

    void submit() { execute(); drain(); }

    void execute() {
        check(list->Close(), "Close");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
    }

    void drain() {
        presenting = false;
        check(queue->Signal(fence.Get(), ++fenceValue), "Signal");
        check(fence->SetEventOnCompletion(fenceValue, fenceEvent), "SetEventOnCompletion");
        if (WaitForSingleObject(fenceEvent, opt.warp ? kSoftwareTimeoutMs : kGpuTimeoutMs) != WAIT_OBJECT_0) fatal("GPU timeout", HRESULT_FROM_WIN32(WAIT_TIMEOUT));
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

    void readImage(ID3D12Resource* from, std::vector<uint8_t>& to) { // drops the row padding
        void* rows = nullptr;
        const D3D12_RANGE range{0, size_t(pitch()) * height}, none{};
        check(from->Map(0, &range, &rows), "Map readback");
        to.resize(size_t(width) * 4 * height);
        for (UINT y = 0; y < height; ++y) memcpy(&to[size_t(y) * width * 4], static_cast<uint8_t*>(rows) + size_t(y) * pitch(), size_t(width) * 4);
        from->Unmap(0, &none);
    }

    void copyImage(ID3D12Resource* from, ID3D12Resource* to) {
        D3D12_TEXTURE_COPY_LOCATION dst{to, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint.Footprint = {kColorFormat, width, height, 1, pitch()};
        D3D12_TEXTURE_COPY_LOCATION src{from, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    // ---- Scene. Axis-aligned flat geometry, so rectangle clears produce color, depth and motion.

    static float clipDepth(float z) { return kFar / (kFar - kNear) * (1 - kNear / z); }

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
        for (int ty = 0; ty < int(height); ty += 120)
            for (int tx = (ty / 120 % 2) * 120; tx < int(width); tx += 240) rects.push_back({tx, ty, tx + 120, ty + 120});
        clearRects(target, tones[1], rects);
        const float white[4] = {1, 1, 1, 1}, orange[4] = {1, 0.5f, 0, 1};
        const D3D12_RECT object = objectRect(x);
        list->ClearRenderTargetView(target, white, 1, &object);
        rects.clear();
        // Uneven, so that a step cannot line one stripe up with another and look like no motion.
        for (const auto& s : {std::pair(15, 40), {75, 90}, {130, 180}, {205, 225}, {260, 285}})
            rects.push_back({x + s.first, kObjectY, x + s.second, kObjectY + kObjectSize});
        clearRects(target, orange, rects);
    }

    void drawScene(bool reset) {
        const auto depthWrite = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        D3D12_RESOURCE_BARRIER in[] = {transition(color.Get(), kShaderRead, kTarget), transition(motion.Get(), kShaderRead, kTarget),
                                       transition(depth.Get(), kShaderRead, depthWrite)};
        if (estimating()) {
            list->ResourceBarrier(1, in);
            drawColor(rtv(0), objectX);
            D3D12_RESOURCE_BARRIER toEstimate[] = {transition(color.Get(), kTarget, kShaderRead), transition(motion.Get(), kShaderRead, kUav)};
            list->ResourceBarrier(2, toEstimate);
            estimator.record(list.Get(), color.Get(), 0, 0, nullptr, motion.Get());
            auto done = transition(motion.Get(), kUav, kShaderRead);
            list->ResourceBarrier(1, &done);
            estimator.accept();
            return;
        }
        list->ResourceBarrier(3, in);
        drawColor(rtv(0), objectX);
        const D3D12_RECT object = objectRect(objectX);
        const float still[4]{}, moving[4] = {-float(kStep), 0, 0, 0}; // current to previous, pixels
        list->ClearRenderTargetView(rtv(1), still, 0, nullptr);
        if (!reset) list->ClearRenderTargetView(rtv(1), moving, 1, &object);
        const auto dsv = dsvHeap->GetCPUDescriptorHandleForHeapStart();
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, clipDepth(kBackgroundZ), 0, 0, nullptr);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, clipDepth(kObjectZ), 0, 1, &object);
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

    Camera camera() const {
        using namespace DirectX;
        Camera c{{}, {}, kNear, kFar, XM_PIDIV4, float(width) / float(height)};
        const XMMATRIX m = XMMatrixPerspectiveFovLH(c.fov, c.aspect, c.nearZ, c.farZ);
        XMStoreFloat4x4(&c.viewToClip, m);
        XMStoreFloat4x4(&c.clipToView, XMMatrixInverse(nullptr, m));
        return c;
    }

    policy::Result generate(const policy::Batch& batch) {
        beginList();
        if (!windowMode()) drawScene(batch.reset); // a captured picture is already in place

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
            const Camera cam = camera();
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
            if (opt.estimate) copyMotionRow();
        }
        if (!opt.synthetic) mark(Marker::SubmitStart);
        submit(); // ends the process on timeout or device loss
        if (!opt.synthetic) mark(Marker::SubmitEnd);
        result.completed = true;
        read(disableReadback.Get(), &result.disable, 1);
        result.read = true;
        if (opt.verify) {
            const double checking = seconds();
            std::swap(previousColor, currentColor);
            readImage(colorReadback.Get(), currentColor);
            readImage(candidateReadback.Get(), candidateImage);
            if (opt.estimate && !batch.reset) checkMotionRow();
            checks += seconds() - checking;
        }
        return result;
    }

    // The row through the object's middle, where the true motion is known.
    void copyMotionRow() {
        auto in = transition(motion.Get(), kShaderRead, kCopySource), out = transition(motion.Get(), kCopySource, kShaderRead);
        list->ResourceBarrier(1, &in);
        D3D12_TEXTURE_COPY_LOCATION dst{motionReadback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32_FLOAT, kLabWidth, 1, 1, kLabWidth * 8};
        const D3D12_TEXTURE_COPY_LOCATION src{motion.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        const UINT y = kObjectY + kObjectSize / 2;
        const D3D12_BOX box{0, y, 0, kLabWidth, y + 1, 1};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        list->ResourceBarrier(1, &out);
    }

    void checkMotionRow() {
        std::vector<float> row(kLabWidth * 2);
        read(motionReadback.Get(), row.data(), row.size() * sizeof(float));
        for (int x = 0; x < int(kLabWidth); ++x) {
            const bool object = x >= objectX && x < objectX + kObjectSize;
            if (!object && x >= objectX - kStep && x < objectX) continue; // just uncovered, no true match exists
            ++motionChecked;
            motionWrong += std::hypot(row[x * 2] + (object ? kStep : 0), row[x * 2 + 1]) > 1;
        }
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
        // Window mode lies over the game: never activated, and mouse input goes through to the game.
        const DWORD style = windowMode() ? WS_POPUP : WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        const DWORD overlay = WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        RECT r{0, 0, LONG(width), LONG(height)};
        AdjustWindowRect(&r, style, FALSE);
        g_window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | (windowMode() ? overlay : 0), wc.lpszClassName,
                                   opt.synthetic ? L"Frame Degen - SYNTHETIC TEST, NOT DLSS" : L"Frame Degen",
                                   style, 0, 0, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
        if (!g_window) fatal("CreateWindow", HRESULT_FROM_WIN32(GetLastError()));
        if (windowMode() && !SetLayeredWindowAttributes(g_window, 0, 255, LWA_ALPHA)) fatal("Overlay window", HRESULT_FROM_WIN32(GetLastError()));
        cloak(true);

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width;
        desc.Height = height;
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

    // ---- Stats meter

    double seconds() const { return double(now()) / ticksPerSecond; }

    void startMeter() {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        ticksPerSecond = double(frequency.QuadPart);
        started = seconds();
        for (meter::Rolling* r : {&meters.real, &meters.ai, &meters.held}) r->start(started);
    }

    std::optional<double> videoMemory() const { // MB used by this process
        ComPtr<IDXGIAdapter3> adapter3;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(adapter.As(&adapter3)) || FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return {};
        return double(info.CurrentUsage) / (1 << 20);
    }

    std::wstring panelText(double t) {
        std::wstring text;
        auto line = [&](const wchar_t* format, auto... values) {
            wchar_t row[Panel::kColumns + 1];
            _snwprintf_s(row, _TRUNCATE, format, values...);
            text += row;
            text += L'\n';
        };
        auto fps = [&](const wchar_t* label, std::optional<double> value) { line(L"%-30ls %8hs fps", label, meter::number(value).c_str()); };
        auto timing = [&](const wchar_t* label, meter::Rolling& r) {
            line(L"%-26ls %8hs %8hs", label, meter::number(r.average(t)).c_str(), meter::number(r.percentile(t, 95)).c_str());
        };
        const auto real = meters.real.rate(t), ai = meters.ai.rate(t);
        line(L"FRAME DEGEN  %ls", opt.synthetic ? L"SYNTHETIC, NOT DLSS" : t - lastImage > 0.3 ? L"DLSS 2x, holding" : L"DLSS 2x active");
        fps(L"Real, captured or rendered", real);
        fps(L"AI, unique generated", ai);
        fps(L"Total, real + AI", meter::sum(real, ai));
        fps(L"Displayed, AI only", ai); // at 2x every image sent to the display is a new generated one
        line(L"%-30ls %8hs /s", L"Held, no new image", meter::number(meters.held.rate(t)).c_str());
        line(L"Held %llu: cuts %llu rejected %llu failed %llu", held, cuts, rejected, failed);
        line(L"Last hold: %hs", lastHold.c_str());
        if (windowMode()) line(L"Pictures skipped %llu, repeated %llu", capture.skipped(), repeats);
        else line(L"Pictures skipped n/a, repeated n/a");
        line(L"%-26ls %8ls %8ls", L"Milliseconds", L"average", L"95%");
        timing(L"Capture pickup", meters.capture);
        timing(L"Motion estimate", meters.motion);
        timing(opt.synthetic ? L"Synthetic images" : L"DLSS and checks", meters.dlss);
        timing(L"Present and wait", meters.present);
        timing(L"All processing", meters.process);
        timing(L"Delay to Present, est.", meters.delay);
        line(L"  (without the display's own delay)");
        timing(L"This meter", meters.meter);
        line(L"Reflex low latency: %ls", opt.synthetic ? L"n/a" : dlss::lowLatencyOn() ? L"on" : L"off");
        line(L"Input %ux%u, output %ux%u", width, height, width, height);
        line(L"%ls", gpu.c_str());
        line(L"Video memory, this app: %hs MB", meter::number(videoMemory()).c_str());
        return text;
    }

    // The two images agree everywhere except under the panel.
    bool sameOutsidePanel(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, bool covered) const {
        if (a.size() != b.size()) return false;
        const size_t row = size_t(width) * 4, left = covered ? size_t(panel.width()) * 4 : 0;
        for (UINT y = 0; y < height; ++y) {
            const size_t from = covered && y < panel.height() ? left : 0;
            if (memcmp(&a[y * row] + from, &b[y * row] + from, row - from)) return false;
        }
        return true;
    }

    bool panelIntact(const std::vector<uint8_t>& image) const {
        for (UINT y = 0; y < panel.height(); ++y)
            if (memcmp(&image[size_t(y) * width * 4], panel.row(y), size_t(panel.width()) * 4)) return false;
        return true;
    }

    // Holds keep the last admitted image. Its panel still has to change.
    void refreshPanel() {
        if (!revealed || (seconds() - panelTime < 0.35 && panelShown == g_controls.meter) || (!panelShown && !g_controls.meter)) return;
        if (!opt.verify) { present(nullptr, false); return; }
        verify::Sample sample;
        present(&sample, false);
        wrongRepaints += !sample.matchesCandidate;
    }

    // Shows the candidate, or again the image that was admitted last.
    HRESULT present(verify::Sample* sample, bool admitted = true) {
        const double before = seconds();
        if (presenting) drain(); // the panel's upload buffer must be free
        const bool covered = g_controls.meter;
        if (covered) {
            if (before - panelTime >= 0.25 || !admitted) { panel.render(panelText(before)); panelTime = before; }
            frame.meter = (seconds() - before) * 1000;
            meters.meter.add(before, *frame.meter);
        }
        ComPtr<ID3D12Resource> back;
        check(swapChain->GetBuffer(swapChain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back)), "GetBuffer");
        beginList();
        if (admitted) {
            auto keep = transition(kept.Get(), kCopySource, kCopyDest), done = transition(kept.Get(), kCopyDest, kCopySource);
            list->ResourceBarrier(1, &keep);
            list->CopyResource(kept.Get(), candidate.Get());
            list->ResourceBarrier(1, &done);
            if (sample) keptImage = candidateImage;
        }
        auto in = transition(back.Get(), D3D12_RESOURCE_STATE_PRESENT, kCopyDest);
        list->ResourceBarrier(1, &in);
        list->CopyResource(back.Get(), kept.Get());
        if (covered) panel.record(list.Get(), back.Get()); // only ever on the swap chain, after admission
        if (sample) {
            auto toRead = transition(back.Get(), kCopyDest, kCopySource);
            list->ResourceBarrier(1, &toRead);
            copyImage(back.Get(), viewerReadback.Get());
        }
        auto out = transition(back.Get(), sample ? kCopySource : kCopyDest, D3D12_RESOURCE_STATE_PRESENT);
        list->ResourceBarrier(1, &out);
        execute(); // the image was admitted from finished work, so only the display has to wait for this copy
        presenting = true;
        if (!opt.synthetic && admitted) mark(Marker::PresentStart);
        if (!revealed && opt.windowed()) ShowWindow(g_window, windowMode() || IsWindowVisible(g_window) ? SW_SHOWNA : SW_SHOW); // still cloaked
        const HRESULT hr = swapChain->Present(1, 0);
        check(hr, "Present");
        if (!opt.synthetic && admitted) mark(Marker::PresentEnd);
        if (sample) { // copied by the same list that wrote the back buffer
            const double checking = seconds();
            drain();
            readImage(viewerReadback.Get(), viewerImage);
            sample->index = 1;
            sample->matchesCandidate = sameOutsidePanel(viewerImage, keptImage, covered) && (!covered || panelIntact(viewerImage));
            sample->matchesPrevious = sameOutsidePanel(viewerImage, previousColor, covered);
            sample->matchesCurrent = sameOutsidePanel(viewerImage, currentColor, covered);
            sample->center = objectCenter(viewerImage, width);
            checks += seconds() - checking;
        }
        if (!revealed && opt.windowed()) {
            check(DwmFlush(), "DwmFlush");
            cloak(false);
        }
        revealed = true;
        panelShown = covered;
        if (admitted) lastImage = seconds();
        else ++repaints;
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
        fprintf(trace, "# qpc_hz %lld\nqpc,source,epoch,serial,mode,index,reset,evaluated,fence,disable,verdict,action,present_hr,"
                       "real_fps,ai_fps,total_fps,held_per_s,capture_ms,motion_ms,dlss_ms,present_ms,process_ms,delay_ms,meter_ms,skipped,repeated,vram_mb\n", hz.QuadPart);
    }

    static int64_t now() {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    }

    void pump() {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_HOTKEY) onKey(msg.wParam == kQuitKey ? 'q' : msg.wParam == kMeterKey ? 'm' : g_controls.on ? '0' : '2');
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        while (!opt.verify && _kbhit()) onKey(_getch());
        refreshPanel();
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
        frame = {seconds()};
        ++source;
        if (!opt.synthetic) { mark(Marker::SimulationStart); mark(Marker::Input); }
        const bool cut = source == 1 || g_controls.cut || objectX + kStep > kEndX;
        g_controls.cut = false;
        if (cut) { objectX = kStartX; ++scene; }
        else objectX += kStep;
        if (!opt.synthetic) mark(Marker::SimulationEnd);
        finishSource(cut);
    }

    // ---- Window mode

    void captureLoop() {
        g_controls.automated = opt.verify != 0;
        g_controls.overlay = true;
        if (!opt.verify && !RegisterHotKey(nullptr, kMeterKey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F8))
            puts("Another program uses Ctrl+Alt+F8. Use m in this console.");
        if (!opt.verify && !(RegisterHotKey(nullptr, kToggleKey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F9) &&
                             RegisterHotKey(nullptr, kQuitKey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F10)))
            puts("Another program uses Ctrl+Alt+F9 or Ctrl+Alt+F10. Use the console keys.");
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        int64_t last = now();
        bool rest = true, front = false, failing = false;
        bool fresh = true; // no previous picture to compare with
        while (!g_controls.quit && (!opt.verify || source < opt.verify)) {
            if (rest && !dlss::sleep()) fatal("Reflex sleep failed", E_FAIL); // once per source
            rest = false;
            WindowCapture::Status status = WindowCapture::Status::None;
            try { status = capture.acquire(50, queue.Get()); }
            catch (const winrt::hresult_error& e) { fatal("Capture failed", e.code()); }
            const int64_t arrived = now();
            pump();
            if (status == WindowCapture::Status::Closed || !IsWindow(opt.target)) { puts("The game window closed."); break; }
            const bool minimized = IsIconic(opt.target);
            if (!minimized && (status == WindowCapture::Status::Resized || capture.changed())) {
                puts("The game window changed. Starting again with its new size.");
                if (!reopen()) break;
                fresh = rest = true;
                front = false;
                last = now();
                continue;
            }
            if (opt.verify && arrived - last > hz.QuadPart * kCaptureTimeoutMs / 1000) fatal("No new pictures from the window", E_FAIL);
            const bool wasFront = std::exchange(front, opt.verify || GetForegroundWindow() == opt.target);
            if (front && !wasFront) warnAboutDisplay();
            const policy::Screen screen = policy::screen({g_controls.on, g_controls.paused, front, minimized, holdingSince ? seconds() - holdingSince : 0});
            if (screen != policy::Screen::Images && screen != policy::Screen::Hold) hide(); // the game's own window shows instead
            if (screen == policy::Screen::Failing && !std::exchange(failing, true)) puts("No usable images for a second. Showing the game until they return.");
            if (g_controls.surfaceLost) { hide(); history.invalidate(); g_controls.surfaceLost = false; }
            if (screen == policy::Screen::Game || screen == policy::Screen::Hold) { history.invalidate(); holdingSince = 0; continue; }
            follow();
            if (status != WindowCapture::Status::Frame) continue;

            const MotionStats stats = analyze();
            const int64_t analyzed = now();
            if (stats.repeated() && !fresh) { ++repeats; continue; }
            estimator.accept();
            // After a long gap the two pictures are no longer neighbours.
            const bool cut = fresh || g_controls.cut || stats.cut() || arrived - last > hz.QuadPart / 4;
            g_controls.cut = fresh = false;
            last = arrived;
            rest = true;
            ++source;
            frame = {double(arrived) / ticksPerSecond, double(capture.delivered()) / ticksPerSecond};
            frame.capture = std::max(0.0, frame.began - *frame.delivered) * 1000; // a newer frame may arrive while this one is read
            frame.motion = 1000.0 * double(analyzed - arrived) / double(hz.QuadPart);
            mark(Marker::SimulationStart);
            mark(Marker::Input);
            mark(Marker::SimulationEnd);
            finishSource(cut);
            if (!holdingSince) failing = false;
            const int64_t spent = now() - arrived;
            if (source > 10) { busy += spent; estimateTime += analyzed - arrived; slowest = std::max(slowest, spent); ++timed; } // the first ones warm up
        }
    }

    // Keep the viewer over the game's picture.
    void follow() {
        if (opt.verify) return;
        POINT at{};
        RECT mine{};
        if (!ClientToScreen(opt.target, &at) || !GetWindowRect(g_window, &mine)) return;
        if (at.x != mine.left || at.y != mine.top) SetWindowPos(g_window, HWND_TOPMOST, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    }

    MotionStats analyze() {
        beginList();
        D3D12_RESOURCE_BARRIER in[] = {transition(color.Get(), kShaderRead, kUav), transition(motion.Get(), kShaderRead, kUav)};
        list->ResourceBarrier(2, in);
        const RECT r = capture.picture();
        estimator.record(list.Get(), capture.texture(), UINT(r.left), UINT(r.top), color.Get(), motion.Get());
        D3D12_RESOURCE_BARRIER out[] = {transition(color.Get(), kUav, kShaderRead), transition(motion.Get(), kUav, kShaderRead)};
        list->ResourceBarrier(2, out);
        submit();
        MotionStats stats{};
        check(estimator.stats(stats), "Motion statistics");
        return stats;
    }

    // ---- One source frame, from either mode, to the viewer

    void finishSource(bool cut) {
        const policy::Batch batch = history.begin(source, kMode, cut);
        const double generating = seconds();
        const policy::Result result = generate(batch);
        const double generated = seconds();
        frame.dlss = (generated - generating) * 1000;
        const policy::Verdict verdict = history.finish(batch, {result});

        verify::Sample sample{source, batch.epoch, kMode};
        sample.currentX = objectX + kObjectSize / 2.0;
        sample.previousX = sample.currentX - kStep;
        if (windowMode() && opt.verify && source > 1) { // measured, since the capture may skip pictures
            sample.previousX = objectCenter(previousColor, width);
            sample.currentX = objectCenter(currentColor, width);
        }
        const bool admit = verdict == policy::Verdict::Admit && history.current(batch) && !g_controls.surfaceLost;
        HRESULT hr = S_OK;
        if (admit) { hr = present(opt.verify ? &sample : nullptr); ++shown; holdingSince = 0; }
        else {
            ++held;
            if (!holdingSince) holdingSince = seconds();
            ++(verdict == policy::Verdict::Seeding ? cuts : verdict == policy::Verdict::Disabled ? rejected : failed);
            lastHold = verdict == policy::Verdict::Seeding ? "scene cut or restart" : verdict == policy::Verdict::Disabled ? "rejected by the generator" :
                       verdict == policy::Verdict::Incomplete ? "generation failed" : "out of date";
        }
        const double finished = seconds();
        frame.process = (finished - frame.began) * 1000;
        if (admit) {
            frame.present = (finished - generated) * 1000;
            if (frame.delivered) frame.delay = (finished - *frame.delivered) * 1000;
        }
        meters.real.add(finished);
        (admit ? meters.ai : meters.held).add(finished);
        for (const auto& [value, to] : {std::pair(frame.capture, &meters.capture), {frame.motion, &meters.motion}, {frame.dlss, &meters.dlss},
                                        {frame.present, &meters.present}, {frame.process, &meters.process}, {frame.delay, &meters.delay}})
            if (value) to->add(finished, *value);
        if (opt.verify) samples.push_back(sample);
        if (trace) {
            fprintf(trace, "%lld,%llu,%llu,%llu,%u,1,%d,%d,%llu,%u,%s,%s,0x%08lX", now(), source, batch.epoch, batch.serial, batch.mode,
                    batch.reset, result.evaluated, fenceValue, result.disable, policy::name(verdict),
                    admit ? "present" : revealed ? "hold" : "hidden", hr);
            const auto real = meters.real.rate(finished), ai = meters.ai.rate(finished);
            for (const auto& value : {real, ai, meter::sum(real, ai), meters.held.rate(finished), frame.capture, frame.motion, frame.dlss, frame.present,
                                      frame.process, frame.delay, frame.meter})
                fprintf(trace, ",%s", meter::number(value, "").c_str());
            if (windowMode()) fprintf(trace, ",%llu,%llu", capture.skipped(), repeats);
            else fputs(",,", trace);
            fprintf(trace, ",%s\n", meter::number(videoMemory(), "").c_str());
        }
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
            printf("Largest distance from the expected position: %.1f px\n", worst);
            if (source > 20 && shown < source / 2) { ++faults; puts("FAULT fewer than half of the sources gave an image"); }
        }
        if (windowMode() || repaints)
            printf("Restarts for a changed window %llu, meter updates during holds %llu\n", restarts, repaints);
        if (wrongRepaints) { ++faults; printf("FAULT %llu meter updates changed the held image\n", wrongRepaints); }
        if (motionChecked) {
            const double wrong = 100.0 * double(motionWrong) / double(motionChecked);
            printf("Estimated motion more than 1 px off: %.2f%% of %zu pixels\n", wrong, motionChecked);
            if (wrong > 5) { ++faults; puts("FAULT motion estimate too inaccurate"); }
        }
        if (timed) {
            LARGE_INTEGER hz;
            QueryPerformanceFrequency(&hz);
            printf("Repeated pictures skipped %llu. Motion estimate %.1f ms. From capture to Present returning: %.1f ms on average, %.1f ms at most, pixel checks included\n",
                   repeats, 1000.0 * double(estimateTime) / double(hz.QuadPart) / double(timed), 1000.0 * double(busy) / double(hz.QuadPart) / double(timed), 1000.0 * double(slowest) / double(hz.QuadPart));
        }
        if (opt.verify && source) printf("Pixel checks, only in this test: %.1f ms per source\n", checks * 1000 / double(source));
        if (opt.debug) {
            printf("D3D12 validation errors and warnings: %zu\n", validationErrors.load());
            faults += validationErrors;
        }
        if (opt.verify)
            printf("%s: %s viewer path. Pixels were copied before Present, not from the display.\n", faults ? "FAIL" : "PASS",
                   opt.synthetic ? "SYNTHETIC (not DLSS)" : "DLSS 2x");
        return faults ? 1 : 0;
    }
};

// ---- Mode and window selection

struct WindowEntry { HWND window; std::wstring title; };

std::vector<WindowEntry> openWindows() {
    std::vector<WindowEntry> found;
    EnumWindows([](HWND window, LPARAM out) -> BOOL {
        DWORD process = 0, cloaked = 0;
        GetWindowThreadProcessId(window, &process);
        DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        wchar_t title[256];
        if (!IsWindowVisible(window) || IsIconic(window) || cloaked || process == GetCurrentProcessId() || window == GetConsoleWindow() ||
            GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW || !GetWindowTextW(window, title, int(std::size(title)))) return TRUE;
        reinterpret_cast<std::vector<WindowEntry>*>(out)->push_back({window, title});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

void printWindows(const std::vector<WindowEntry>& windows) {
    for (size_t i = 0; i < windows.size(); ++i)
        printf("%3zu  0x%llX  %s\n", i + 1, reinterpret_cast<unsigned long long>(windows[i].window), winrt::to_string(windows[i].title).c_str());
}

// The handle from --list-windows, or part of a title that fits exactly one window.
HWND findWindow(const std::wstring& name) {
    if (name.starts_with(L"0x")) {
        const HWND window = reinterpret_cast<HWND>(wcstoull(name.c_str(), nullptr, 16));
        return IsWindow(window) ? window : nullptr;
    }
    std::vector<WindowEntry> matches;
    for (const WindowEntry& w : openWindows())
        if (FindStringOrdinal(FIND_FROMSTART, w.title.c_str(), -1, name.c_str(), -1, TRUE) >= 0) matches.push_back(w);
    if (matches.size() == 1) return matches[0].window;
    if (matches.size() > 1) { puts("Several windows match. Use more of the title or the handle."); printWindows(matches); }
    return nullptr;
}

const char* kPlanned = "Injector mode is planned and does not exist yet. See docs/plan.md. Use Window mode instead.\n";

bool chooseMode(Options& opt) {
    for (;;) {
        puts("Frame Degen\n  1  Window    capture a game window, estimate motion, show DLSS 2x images over it\n"
             "  2  Injector  planned, not available\n  3  Lab       built-in test scene\nPress 1 or 3, or q to quit.");
        const int key = _getch();
        if (key == '1') { opt.mode = Mode::Window; return true; }
        if (key == '2') { fputs(kPlanned, stdout); continue; }
        if (key == '3') { opt.mode = Mode::Lab; return true; }
        if (key == 'q' || key == 27 || key == 3 || key == EOF) return false;
    }
}

bool chooseWindow(Options& opt) {
    const std::vector<WindowEntry> windows = openWindows();
    printWindows(windows);
    fputs("Number of the game window: ", stdout);
    char line[16]{};
    if (!fgets(line, sizeof line, stdin)) return false;
    const long n = strtol(line, nullptr, 10);
    if (n < 1 || size_t(n) > windows.size()) return false;
    opt.target = windows[size_t(n) - 1].window;
    puts("Switch to the game. The viewer appears while the game is in front.");
    return true;
}

const char* kUsage =
    "FrameDegen [options]\n"
    "  (none)          Ask for a mode.\n"
    "  --mode MODE     window: capture a game window and show DLSS 2x images over it.\n"
    "                  lab: built-in test scene. injector: planned, not available.\n"
    "  --window NAME   Window to capture, by part of its title or by handle. Implies --mode window.\n"
    "  --list-windows  Print the windows that can be chosen, then exit.\n"
    "  --capability    Print the adapter, driver and DLSS mode report, then exit.\n"
    "  --synthetic     Lab only. Test the viewer path with synthetic images and injected faults. Not DLSS.\n"
    "  --estimate      Lab only. Use estimated motion and flat depth, as Window mode does.\n"
    "  --warp          Use the software adapter.\n"
    "  --verify N      Run N source frames, compare pixels before Present, exit 1 on any fault.\n"
    "                  Runs without showing a window. In Window mode it needs the test window, see docs.\n"
    "  --no-meter      Start without the stats panel. Ctrl+Alt+F8 or m switches it.\n"
    "  --show          Lab only. Show the viewer window during --verify.\n"
    "  --trace FILE    Write a CSV line per source frame.\n"
    "  --debug-layer   Enable D3D12 validation and fail on its messages.\n";

bool parse(int argc, wchar_t** argv, Options& opt) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--synthetic") opt.synthetic = true;
        else if (arg == L"--estimate") opt.estimate = true;
        else if (arg == L"--warp") opt.warp = true;
        else if (arg == L"--debug-layer") opt.debug = true;
        else if (arg == L"--no-meter") opt.meter = false;
        else if (arg == L"--show") opt.show = true;
        else if (arg == L"--capability") opt.capability = true;
        else if (arg == L"--list-windows") opt.listWindows = true;
        else if (arg == L"--window" && i + 1 < argc) opt.targetName = argv[++i];
        else if (arg == L"--mode" && i + 1 < argc) {
            const std::wstring mode = argv[++i];
            if (mode == L"lab") opt.mode = Mode::Lab;
            else if (mode == L"window") opt.mode = Mode::Window;
            else if (mode == L"injector") opt.mode = Mode::Injector;
            else return false;
        }
        else if (arg == L"--trace" && i + 1 < argc) opt.trace = argv[++i];
        else if (arg == L"--verify" && i + 1 < argc) {
            wchar_t* end = nullptr;
            const long n = wcstol(argv[++i], &end, 10);
            if (*end || n < 2) return false;
            opt.verify = uint64_t(n);
        } else return false;
    }
    if (!opt.targetName.empty() && opt.mode == Mode::Unset) opt.mode = Mode::Window;
    if (opt.mode == Mode::Unset && (opt.synthetic || opt.estimate || opt.verify || opt.capability || opt.show)) opt.mode = Mode::Lab;
    if (opt.mode == Mode::Window && (opt.synthetic || opt.estimate || opt.show || (opt.verify && opt.targetName.empty()))) return false;
    return opt.mode == Mode::Window || opt.targetName.empty();
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    Options opt;
    if (!parse(argc, argv, opt)) { fputs(kUsage, stderr); return 64; }
    setvbuf(stdout, nullptr, _IONBF, 0); // keep the report when a driver or runtime crashes the process
    SetConsoleOutputCP(CP_UTF8);         // window titles
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment();
    if (opt.listWindows) { printWindows(openWindows()); return 0; }
    if (opt.mode == Mode::Unset && !chooseMode(opt)) return 0;
    if (opt.mode == Mode::Injector) { fputs(kPlanned, stderr); return 2; }
    if (opt.mode == Mode::Window && !opt.capability) {
        if (opt.targetName.empty()) { if (!chooseWindow(opt)) { fputs("No window chosen.\n", stderr); return 64; } }
        else if (!(opt.target = findWindow(opt.targetName))) { fputs("No single window matches. Try --list-windows.\n", stderr); return 64; }
    }
    return App(opt).run();
}
