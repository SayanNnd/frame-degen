# Direct NGX implementation contract

For the first implementation, use one process, one adapter, one D3D12 direct queue and one audience swap chain. Own the final presentation call. Keep game color and every unverified candidate offscreen, including before initialization and during recovery.

## Machine and build inputs

| Item | Selection and checks |
| --- | --- |
| Test OS | Windows 11 x64, Hardware-accelerated GPU Scheduling enabled, reboot after changing it. NVIDIA's [FG guide][fg] p. 2 lists Windows 10 build 19041 and driver 520 as historical floors. Use a current supported Game Ready or Studio driver and log exact versions. Check runtime requirements on every device. |
| Hardware | RTX 40 series for 2× coverage. Arrange RTX 50 series with a runtime exposing five intermediates for all fixed modes. Add an unsupported adapter test. A high refresh display or lossless GPU capture helps separate output counts from physical refresh limits. [GPU guidance][ui] |
| Tools | Suggested C++ with MSVC, Windows SDK, DXC for shaders, D3D12 debug layer and DXGI. Link D3D12 and DXGI. Start with 1920×1080 SDR, native resolution, no HDR, VRR, overlays, motion blur, jitter, upscaling, dynamic resolution, frame overrides or competing frame generators. |
| NGX | Obtain [DLSS v310.9.16][sdk] separately. Add its [include directory][headers]. Use `nvsdk_ngx.h` and `nvsdk_ngx_helpers_dlssg_d3d.h`. The [old helper][old] is deprecated. For Windows x64 Release, link [`nvsdk_ngx_d.lib` for /MD or `nvsdk_ngx_s.lib` for /MT][libs]. Match debug runtime and iterator settings in other builds. |
| Runtime | Place the official `lib/Windows_x86_64/dev/nvngx_dlssg.dll` next to the lab executable or configure a trusted SDK search path. Repeat acceptance tests with the matching `rel` runtime. Use a writable application-data location for logs. Keep DLLs and raw traces out of commits. [Guide][fg] pp. 6–10 |
| Latency | Direct NGX needs [Reflex][reflex]. `src/reflex.h` resolves the few NVAPI entry points from the driver. The driver reports low latency as off until frames have been presented, so check it again during the run. Keep Reflex Low Latency enabled with FG, and PC latency markers active as specified in [UI checklist pp. 4–5][ui]. Streamline's own DLSS-G path separately requires [sl.reflex and PCL][slreflex]. Avoid two presentation managers. |

## Initialization order

1. Start the viewer hidden. Create the device, direct queue, command allocators, fence/event and a flip-model swap chain with at least two buffers. Keep rendering offscreen while hidden. Reveal the viewer only with a verified image ready for display. Prevent window background paint, uninitialized buffers and inherited game imagery from appearing during startup. See [DXGI flip model][flip].
2. Initialize Reflex and validate low-latency status. Initialize NGX on the chosen device with `NVSDK_NGX_D3D12_Init_with_ProjectID`, a persistent project GUID, `NVSDK_NGX_ENGINE_TYPE_CUSTOM` for a custom renderer, engine version and writable data path. Use NVIDIA's application ID only if assigned. See [NGX declarations][ngx] and [guide][fg] pp. 8–10.
3. Call `NVSDK_NGX_D3D12_GetCapabilityParameters`. Check the call result and [`NVSDK_NGX_Parameter_FrameGeneration_Available`][caps]. Record init result, update requirement and minimum driver fields when available. Resolve [the full mode list](modes.md). Use a separate mutable map from `NVSDK_NGX_D3D12_AllocateParameters` for feature operations. Serialize NGX calls on one thread.
4. Allocate the resources below. Fill [`NVSDK_NGX_DLSSG_Create_Params`][params] with Width, Height, NativeBackbufferFormat, RenderWidth, RenderHeight and DynamicResolutionScaling false. Keep asynchronous creation disabled. Use the device's creation and visibility masks. Call [`NGX_D3D12_CREATE_DLSSG`][helper] on an open recording command list. Submit it and confirm completion. Treat NGX as modifying command-list state. Rebind subsequent render state or start a fresh list.
5. Start a new history epoch. The first input seeds the feature. Ignore all outputs for that input regardless of returned bytes. Run the next consecutive pair through the admission rules below.

## Resources and coordinate conventions

Use the [guide][fg] pp. 17–22 and 96–104, [D3D12 bindings][helper] and [engine parameter struct][params]. Keep all inputs for one batch coherent and alive until GPU completion.

| Binding | Proposed contents | State before evaluation |
| --- | --- | --- |
| `pBackbuffer` | Full post-processed game color in a private RGBA8 UNORM texture. No swap-chain buffer or HUD. | `NON_PIXEL_SHADER_RESOURCE` |
| `pDepth` | Current hardware depth, shader-readable. For example R32 typeless storage with D32_FLOAT depth view and R32_FLOAT shader view. Match reversed Z flag to projection. | `NON_PIXEL_SHADER_RESOURCE` |
| `pMVecs` | RG32_FLOAT XY, current to previous position, including camera and object motion. Positive X right, Y down. | `NON_PIXEL_SHADER_RESOURCE` |
| `pHudless`, `pUI`, `pUIAlpha`, distortion | Null for the HUD-free test. If adding UI later, match tone mapping and follow premultiplied alpha guidance. | Shader readable if supplied |
| `pOutputInterpFrame` | Separate UAV texture per index with same dimensions and format as input color. | `UNORDERED_ACCESS` |
| `pOutputRealFrame` | Null in all viewer runs. | None |
| `pOutputDisableInterpolation` | Separate default-heap UAV buffer per index, at least four bytes. First byte is authoritative. The SDK marks this optional. Frame Degen requires it. [Definition][flag] | `UNORDERED_ACCESS` |
| Readback | Four bytes per index in a readback heap buffer. Never pass the readback heap itself to NGX. | `COPY_DEST` |

Supply [`NVSDK_NGX_DLSSG_Opt_Eval_Params`][params] even though its name suggests optional data. Value-initialize it, retain its member defaults and fill all relevant fields explicitly. Use row-major, post-multiply, unjittered view-to-clip and inverse, current-clip-to-previous-clip and inverse. Set world position, normalized right/up/forward, near/far planes, FOV in radians, aspect, projection type, depth inversion, camera-motion inclusion, invalid-vector sentinel, dilation, jitter and HDR flags consistently. Define valid zero motion distinctly from any invalid-vector sentinel. Keep color, depth and motion spatially aligned across the whole image.

**Motion pitfall.** The [header comment][params] describes normalization. The [guide][fg] pp. 19, 21, 96–97 and 103–104 explicitly specify pixel displacement for direct NGX. The [helper][helper] forwards scale factors. Start with pixel vectors and scale (1, 1). For UV displacement use (motion width, motion height) with signs adjusted to the coordinate system. Verify that an object moving 16 pixels right has a current-to-previous X vector of −16. Inspect the development visualization before assessing output quality.

## Single safe route to the viewer

```text
offscreen rendered color + depth + motion + camera data
                       |
                 NGX evaluation
                       |
         candidate texture + disable buffer
                       |
        fence completion and batch validation
                 /                 \
          accepted                  rejected
              |                         |
      full texture copy            skip viewer update
              |                    hold image or stay hidden
       viewer backbuffer
              |
           Present
```

**A rejection skips the viewer update.** Before the first verified image, stay hidden. During gaps, leave the last verified image on screen without writing another backbuffer or calling viewer `Present`. Continue input, simulation and NGX evaluation independently of viewer presents. Keep the source frame limiter active so skipping VSync waits cannot spin the game loop.

Discard queued images from an invalidated history. A previously displayed image may remain visible across a cut, but never submit it as a fresh result or use it to seed NGX. Longer gaps can look frozen. Report interruptions in the separate controls. Hide the viewer on shutdown, disabled generation, unrecoverable failure or loss of the display surface.

Use a blocking reference run before optimizing. Preserve this order.

1. Begin each simulation frame with [Reflex sleep][sleep] once before sampling input. Keep one monotonic simulation ID. Mark simulation, input, render submission and presents using the [latency markers][markers]. Use the Reflex SDK's guidance for additional out-of-band presents. Confirm multi-present marker association with NVIDIA before interpreting latency at 3× and above. Never invent simulation ticks for generated images.
2. Freeze input resources, epoch, source ID and [mode](modes.md). Reject missing resources or invalid camera data before submitting work. On a history break assert `reset`. An explicitly reset batch seeds history without updating the viewer. If evaluation was skipped, the next evaluated batch must seed again.
3. Before each index, initialize its disable buffer to nonzero, for example four 0xFF bytes copied from an upload buffer in `COPY_DEST` state on the destination. Transition it to UAV. Initialize the private candidate texture and order any UAV clear with a UAV barrier. Never present the initialization contents as a fallback. Use a fresh submission serial and mark CPU eligibility false. An unwritten flag must never look valid.
4. Populate `NVSDK_NGX_D3D12_DLSSG_Eval_Params` and the engine parameters. Call `NGX_D3D12_EVALUATE_DLSSG` once per index. On failure invalidate the whole batch and reinitialize history before retrying. Transition each disable buffer to `COPY_SOURCE`, [copy four bytes][copybuf] to its own readback offset and transition completed candidates to `COPY_SOURCE`. Follow [D3D12 barrier rules][barriers].
5. Close and submit in order. Signal the direct queue fence and wait with a bounded timeout. Check completion and device health before reading. [Map does not synchronize GPU writes][readback]. [UINT64_MAX on the fence means device removal][fence]. A timeout never permits reuse of an in-flight slot. Quarantine pending work until completion or device teardown.
6. Admit a batch only when all conditions below hold. An SDK-declared scene cut with successful evaluation already resets history internally. Reject its images and use that input as the new seed. Avoid forcing another reset solely because a reset batch returned a nonzero byte. That creates a permanent reset loop.

```text
active, supported, same mode and epoch
AND consecutive inputs with an established previous source
AND no reset, pause, menu, cut or reconfiguration on this input
AND all expected indices exactly once in order
AND all evaluations, submission, fence and readback succeeded
AND every result matches its source, index, serial and live resources
AND every disable byte is zero
```

7. For each scheduled output, recheck epoch eligibility. Skip rejected or stale results before touching the viewer. For a verified result, get [the current swap-chain buffer index][index]. Transition that buffer from `PRESENT` to `COPY_DEST` and [copy the full compatible candidate][copy]. Transition back to `PRESENT`, call [Present][present] with sync interval 1 for the baseline and check the result. Fence the last GPU consumer before reusing resources or resetting allocators. The presentation function receives only validated candidates. No game color handle, debug blit, UI pass or default original-frame branch may reach it.
8. On device failure, stop publishing and hide or close the viewer. A failed Present may leave a prior verified image visible. Never hand control to ordinary game presentation on that window. Log the reason externally.

For performance work, measure CPU waits first. If readback stalls dominate, check completed batches asynchronously and hold the displayed image until a verified batch is ready. Preserve submission order, per-slot ownership, nonzero initialization, barriers and failure checks. Re-run the same leak tests before adopting it.

## Lifecycle

| Event | Required behavior |
| --- | --- |
| Pause, load, menu or loss of focus | Hold the last verified image and invalidate queued images. On return require fresh history. |
| Minimize or FG off | Hide the viewer and invalidate queued images. Reveal only with a fresh verified result. |
| Camera teleport, seek, hard cut or missing input ID | Begin a new epoch, set reset and suppress that whole pair. Resume on a verified continuous pair. |
| Fixed mode switch | Hold the current image while [changing modes](modes.md). Discard any pending results from the previous mode. |
| Resize, display change or HDR toggle | Hide before invalidating the surface, stop issuing work, drain GPU and release references before [ResizeBuffers][resize]. Recreate resources and feature when dimensions or format change. Reject unsupported formats. Reset history and reveal with the first verified image on the new surface. |
| Shutdown | Stop submission, wait for pending use, release feature via `NVSDK_NGX_D3D12_ReleaseFeature`, destroy allocated parameter maps via `NVSDK_NGX_D3D12_DestroyParameters`, call `NVSDK_NGX_D3D12_Shutdown1` with the device, then release device resources. See [guide][fg] pp. 9–16 and [API declarations][ngx]. |

## Moving into a game

Use Microsoft's [MiniEngine ModelViewer][mini] as a concrete source-access test after the synthetic scene. This is a D3D12 sample with camera controls. It does not establish compatibility with retail games.

* [ModelViewer.cpp][model] uses `g_SceneDepthBuffer`, produces camera velocity, resolves temporal effects and renders particles. Start with camera-only motion and no particles. Verify per-object vectors before enabling moving objects.
* [CameraVelocityCS.hlsl][velocity] packs previous minus current pixel position. [UnpackVelocity][unpack] shows why the packed buffer cannot be passed directly. Convert XY into a shader-readable floating-point texture. Check the actual depth and jitter conventions separately.
* [Display.cpp][display] can draw directly into the swap chain on multiple SDR branches, composite overlays and call Present. Route all final SDR scene work into private color before UI. Replace the final display write with the validated path. Disable the original HDR and debug paths in the prototype. Keep frame timing and input progressing when no candidate is shown.
* Audit every code path that writes, resolves, clears, presents or replaces the viewer surface. Trace alt-tab, window creation, loading movies and crash recovery. Confirm there is exactly one final owner before enabling audience mode. Preserve [Microsoft's license](https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/LICENSE) if adapting the sample.

For another game, require a documented way to access these resources and replace final output, or a separate dedicated viewer fed by a supported renderer export. If neither is available, only the [planned Window and Injector modes](plan.md) apply, with their stated limits. Do not promise that every game works.

[fg]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-FG%20Programming%20Guide.pdf
[ui]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/RTX%20UI%20Developer%20Guidelines.pdf
[sdk]: https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16
[headers]: https://github.com/NVIDIA/DLSS/tree/v310.9.16/include
[libs]: https://github.com/NVIDIA/DLSS/tree/v310.9.16/lib/Windows_x86_64/x64
[old]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_helpers_dlssg.h
[ngx]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx.h
[caps]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L48-L52
[params]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_params_dlssg.h
[helper]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_helpers_dlssg_d3d.h
[flag]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L118-L123
[reflex]: https://developer.nvidia.com/performance-rendering-tools/reflex
[slreflex]: https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideReflex.md
[sleep]: https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi.h#L18327-L18390
[markers]: https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi.h#L18507-L18571
[flip]: https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model
[copybuf]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-copybufferregion
[barriers]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12
[readback]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/readback-data-using-heaps
[fence]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue
[index]: https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiswapchain3-getcurrentbackbufferindex
[copy]: https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-copyresource
[present]: https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present
[resize]: https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-resizebuffers
[mini]: https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/MiniEngine/readme.md
[model]: https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/MiniEngine/ModelViewer/ModelViewer.cpp#L290-L361
[velocity]: https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/MiniEngine/Core/Shaders/CameraVelocityCS.hlsl
[unpack]: https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/MiniEngine/Core/Shaders/PixelPacking_Velocity.hlsli
[display]: https://github.com/microsoft/DirectX-Graphics-Samples/blob/6cbc15a09be3cfda26a02791e9f9321ba5e62b4e/MiniEngine/Core/Display.cpp#L414-L515
