#include "dlss.h"

#ifndef FRAMEUNGEN_DLSS

namespace dlss {
Capability init(ID3D12Device*, const wchar_t*, bool) {
    return {false, {}, {"DLSS: not in this build, configure with NGX_SDK_DIR and NVAPI_DIR"}};
}
bool create(ID3D12GraphicsCommandList*, uint32_t, uint32_t, DXGI_FORMAT) { return false; }
bool evaluate(ID3D12GraphicsCommandList*, const EvalInputs&, const Camera&) { return false; }
bool sleep() { return false; }
bool mark(Marker, uint64_t) { return false; }
void shutdown() {}
}

#else

#include <nvapi.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers_dlssg_d3d.h>
#include <cfloat>
#include <cstdio>
#include <cstring>

namespace {
ID3D12Device* g_device;
NVSDK_NGX_Parameter* g_params;
NVSDK_NGX_Handle* g_feature;
bool g_ngx, g_nvapi;

std::string hex(const char* what, unsigned value) {
    char text[128];
    snprintf(text, sizeof text, "%s: 0x%08X", what, value);
    return text;
}

bool enableReflex(std::vector<std::string>& report) {
    NvAPI_Status status = NvAPI_Initialize();
    report.push_back(hex("NvAPI_Initialize", unsigned(status)));
    if (status != NVAPI_OK) return false;
    g_nvapi = true;
    NV_SET_SLEEP_MODE_PARAMS mode{};
    mode.version = NV_SET_SLEEP_MODE_PARAMS_VER;
    mode.bLowLatencyMode = NV_TRUE;
    status = NvAPI_D3D_SetSleepMode(g_device, &mode);
    report.push_back(hex("Reflex SetSleepMode", unsigned(status)));
    if (status != NVAPI_OK) return false;
    NV_GET_SLEEP_STATUS_PARAMS current{};
    current.version = NV_GET_SLEEP_STATUS_PARAMS_VER;
    status = NvAPI_D3D_GetSleepStatus(g_device, &current);
    report.push_back(hex("Reflex GetSleepStatus", unsigned(status)) +
                     (current.bLowLatencyMode ? ", low latency on" : ", low latency off"));
    return status == NVAPI_OK && current.bLowLatencyMode;
}
}

namespace dlss {

Capability init(ID3D12Device* device, const wchar_t* dataPath, bool hags) {
    Capability cap;
    g_device = device;
    bool reflex = enableReflex(cap.report);

    NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID("6b0d5c1e-3f0a-4d0e-9a5e-0c7b1c5f2a94",
        NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.1", dataPath, device);
    cap.report.push_back(hex("NGX init", unsigned(r)));
    if (NVSDK_NGX_FAILED(r)) return cap;
    g_ngx = true;

    NVSDK_NGX_Parameter* caps = nullptr;
    r = NVSDK_NGX_D3D12_GetCapabilityParameters(&caps);
    cap.report.push_back(hex("NGX capability query", unsigned(r)));
    if (NVSDK_NGX_FAILED(r) || !caps) return cap;

    for (const char* key : {NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult,
                            NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver,
                            NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMajor,
                            NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMinor}) {
        unsigned value = 0;
        if (NVSDK_NGX_SUCCEED(caps->Get(key, &value))) cap.report.push_back(hex(key, value));
    }
    unsigned available = 0;
    r = caps->Get(NVSDK_NGX_Parameter_FrameGeneration_Available, &available);
    bool usable = NVSDK_NGX_SUCCEED(r) && available;
    cap.report.push_back(usable ? "FrameGeneration.Available: yes" : hex("FrameGeneration.Available: no, query", unsigned(r)));

    unsigned count = 0;
    r = caps->Get(NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax, &count);
    if (NVSDK_NGX_SUCCEED(r)) {
        cap.maxCount = count;
        cap.report.push_back("DLSSG.MultiFrameCountMax: " + std::to_string(count));
    } else {
        cap.report.push_back(hex("DLSSG.MultiFrameCountMax query", unsigned(r)));
        // Only a missing key means single generation. Any other failure is an error.
        if (r != NVSDK_NGX_Result_FAIL_UnsupportedParameter) usable = false;
    }
    NVSDK_NGX_D3D12_DestroyParameters(caps);

    if (usable && hags && reflex) {
        r = NVSDK_NGX_D3D12_AllocateParameters(&g_params);
        cap.report.push_back(hex("NGX AllocateParameters", unsigned(r)));
        cap.supported = NVSDK_NGX_SUCCEED(r) && g_params;
    }
    return cap;
}

bool create(ID3D12GraphicsCommandList* list, uint32_t width, uint32_t height, DXGI_FORMAT format) {
    NVSDK_NGX_DLSSG_Create_Params p{width, height, unsigned(format), width, height, false};
    NVSDK_NGX_Parameter_SetUI(g_params, NVSDK_NGX_DLSSG_Parameter_AsyncCreateEnabled, 0);
    NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSSG(list, 1, 1, &g_feature, g_params, &p);
    if (NVSDK_NGX_FAILED(r)) fprintf(stderr, "%s\n", hex("DLSS-FG create", unsigned(r)).c_str());
    return NVSDK_NGX_SUCCEED(r);
}

bool evaluate(ID3D12GraphicsCommandList* list, const EvalInputs& in, const Camera& camera) {
    NVSDK_NGX_D3D12_DLSSG_Eval_Params eval{};
    eval.pBackbuffer = in.color;
    eval.pDepth = in.depth;
    eval.pMVecs = in.motion;
    eval.pOutputInterpFrame = in.output;
    eval.pOutputDisableInterpolation = in.disable;

    NVSDK_NGX_DLSSG_Opt_Eval_Params opt{};
    opt.multiFrameCount = in.count;
    opt.multiFrameIndex = in.index;
    // The lab camera never moves, so both reprojection matrices are identity.
    const DirectX::XMFLOAT4X4 identity(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    memcpy(opt.cameraViewToClip, &camera.viewToClip, sizeof identity);
    memcpy(opt.clipToCameraView, &camera.clipToView, sizeof identity);
    memcpy(opt.clipToLensClip, &identity, sizeof identity);
    memcpy(opt.clipToPrevClip, &identity, sizeof identity);
    memcpy(opt.prevClipToClip, &identity, sizeof identity);
    opt.mvecScale[0] = opt.mvecScale[1] = 1; // vectors are pixel displacements
    opt.cameraRight[0] = opt.cameraUp[1] = opt.cameraFwd[2] = 1;
    opt.cameraNear = camera.nearZ;
    opt.cameraFar = camera.farZ;
    opt.cameraFOV = camera.fov;
    opt.cameraAspectRatio = camera.aspect;
    opt.cameraMotionIncluded = true;
    opt.reset = in.reset;
    opt.motionVectorsInvalidValue = FLT_MAX;

    NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSSG(list, g_feature, g_params, &eval, &opt);
    if (NVSDK_NGX_FAILED(r)) fprintf(stderr, "%s\n", hex("DLSS-FG evaluate", unsigned(r)).c_str());
    return NVSDK_NGX_SUCCEED(r);
}

bool sleep() { return NvAPI_D3D_Sleep(g_device) == NVAPI_OK; }

bool mark(Marker marker, uint64_t frame) {
    static constexpr NV_LATENCY_MARKER_TYPE types[] = {SIMULATION_START, SIMULATION_END, RENDERSUBMIT_START,
                                                       RENDERSUBMIT_END, PRESENT_START, PRESENT_END, INPUT_SAMPLE};
    NV_LATENCY_MARKER_PARAMS p{};
    p.version = NV_LATENCY_MARKER_PARAMS_VER;
    p.frameID = frame;
    p.markerType = types[int(marker)];
    return NvAPI_D3D_SetLatencyMarker(g_device, &p) == NVAPI_OK;
}

void shutdown() {
    if (g_feature) NVSDK_NGX_D3D12_ReleaseFeature(g_feature);
    if (g_params) NVSDK_NGX_D3D12_DestroyParameters(g_params);
    if (g_ngx) NVSDK_NGX_D3D12_Shutdown1(g_device);
    if (g_nvapi) NvAPI_Unload();
    g_feature = nullptr;
    g_params = nullptr;
    g_ngx = g_nvapi = false;
}

}
#endif
