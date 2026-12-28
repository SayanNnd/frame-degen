# AMD FSR generated-only presentation

**Use `ffxConfigureDescFrameGeneration.onlyPresentGenerated = true` for normal interpolation.** AMD's sample exposes **Present interpolated only** and applies it on each configure call. The public FSR 3 swapchain then omits the real frame. **The switch alone can still show a normal frame**, including the first frame after a reset. The planned integration targets [AMD FSR SDK v2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0). Hardware and game behavior remain untested. [Header][config] · [Sample control][control] · [Per-frame assignment][assignment] · [DX12 scheduling][sched] · [Reset shader][shader]

## Which integrations qualify

Start with a game or sample that already generates FSR frames and presents through AMD's replacement swapchain. Keep rendering source frames and calling the game's proxy `Present`. AMD consumes those images and schedules the final presents downstream. The FSR 3 DX12 callback requests one generated frame per input and queues at most one generated image. At 60 rendered frames/s, expect at most about 60 new interpolated images/s with the real slot hidden, assuming no resets or drops. [Color inputs][color] · [Proxy present][present] · [Dispatch][dispatch] · [Scheduling][sched]

In an integration you control, set just the public field on the existing descriptor before `ffxConfigure` each frame. Preserve the swapchain, callbacks, user contexts, extension chain, flags, UI and generation rectangle. Keep the same frame ID across configuration, preparation and generation. Increment it once per rendered frame. The FSR 3 provider maps this field to `FfxFrameGenerationConfig.onlyPresentInterpolated`. With `FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY` it skips updating the swapchain. A game that owns final presentation needs its own filter there. An FSR upscaling option alone supplies no evidence of this path. [API guide][guide] · [Provider][provider] · [Sample without a swapchain context][nosc] · [Custom presentation][custom]

The public field also exists in [FidelityFX SDK v1.1.4][legacy], with a corresponding [DX12 real-frame check][legacydx]. Match the game's actual API version and descriptor type. For a new integration, SDK 2.1+ requires version structures chained at creation for [frame generation][version] and [the swapchain][scversion]. Preserve display-sized color, depth, motion vectors, camera data and reset state. Use `ffxConfigure` → `ffxDispatch` with `PrepareV2` → generation dispatch, possibly inside the swapchain callback. The ML provider requires this order. [Inputs][inputs] · [ML requirements][ml] · [Sample configuration][assignment]

## Where a real frame can appear

| Condition | Evidence and consequence |
|---|---|
| Interpolation running | With FG enabled and a callback or registered command list, the public swapchain checks `!presentInterpolatedOnly` before queuing the real slot on [DX12][sched] and [Vulkan][vksched]. |
| FG off, or neither callback nor registered commands | Both [DX12][present] and [Vulkan][vkpresent] take the ordinary UI and present path. DX12 passes `false` for the generated flag and calls the underlying `Present` after composition. Returning an error from the callback does not veto that call. [DX12 composition][composition] |
| First dispatch, explicit reset, frame ID jump or scene cut | FSR 3 [initializes reset][first], [combines reset sources][reset] and [zeros the shader counter on reset or scene change][setup]. At zero, [the shader copies the current backbuffer][shader]. The [presentation label follows the scheduled frame type][label], so even `isGeneratedFrame == true` can identify a copy. |
| Partial generation rectangle or separately composited UI | Pixels outside the rectangle come from the current image. UI may be added afterwards. Decide whether to preserve the HUD, and mask areas outside the generated scene if required. [Shader][shader] · [UI composition][ui] · [Letterboxing][color] |
| Dispatch failure | The FSR 3 DX12 code initializes `numGeneratedFrames` to one, drops commands on callback failure and separately tests the count to select an output. A nonzero count alone cannot prove a valid write. [Dispatch][dispatch] |

## Strict display policy for Frame Ungen

Keep the viewer hidden until the first verified interpolation. On a reset or rejected result, hold the last displayed image. Keep calling the game’s proxy `Present` so generation can progress. In a controlled integration, use [`presentCallback`][ui] to inspect [`isGeneratedFrame` and `frameID`][callback] and write the entire `outputSwapChainBuffer`. If the proxy must present on every call, retain a separate GPU copy of the last verified output and copy it into the full destination on rejection. Fence its lifetime and count that repeat as a hold. When no safe copy exists, keep the audience surface hidden. If the proxy cannot enforce this, use a separate viewer that only receives verified images. AMD documents callback delivery even with FG disabled. Protect the final output independently during swapchain replacement or callback removal. [Disabled FG][disabled] · [Shutdown][shutdown] · [Synchronization][sync]

To reject automatic scene-cut copies in a source build, propagate the [shader's reset decision][setup] to the final compositor with the same frame's output, for example via a GPU flag. The [public presentation descriptor][callback] has no scene-change result. Where validation or final output control is unavailable, mark strict mode unsupported. Pixel equality cannot distinguish a copy from valid interpolation of a still scene.

## Provider and hardware boundaries

The inspected code covers [FSR 3.1.6][sr] and the [3.1.7 swapchain][sc]. AMD also ships [ML FG 4.0.2][ml] and [swapchain 4.0.0][scchoice]. Record both active providers via [`ffxQueryGetProviderVersion`][query] and log GPU, driver and graphics API. AMD can [override the swapchain through the driver][custom]. Validate each combination separately. The public 3.x source establishes no guarantee about 4.x internals.

FSR 3.1.6 requires typed UAV loads and `R16G16B16A16_UNORM` support. ML 4.0.2 requires Windows 11, Radeon RX 9000 series or later and DX12 Agility SDK 1.4.9+ or Vulkan 1.2+. AMD targets at least 60 input FPS for 3.1.6 and 30 for 4.0.2. The full debug view adds diagnostic graphics on FSR 3 and is unsupported on ML. [FSR 3 limits][sr] · [ML limits][ml] · [Frame rates][rates] · [Debug view][debug]

## Verification plan

1. Run AMD's sample on DX12 with FG enabled. Record the control run with **Present interpolated only** off, then repeat with it on. Log each callback's frame ID, generated flag, dispatch result and final decision. Capture the displayed output separately. Use [tear lines and reset indicators][markers] to identify generated slots and resets in diagnostic runs.
2. Use moving content with a unique source-frame marker inside the generated scene, before UI. Compare the final image with each input and the shader validity signal. Trigger [Reset Frame Interpolation and Simulate present skip][control], automatic hard cuts, FG toggles, missing commands and dispatch failure. Repeat across resize, focus loss, recreation, UI modes, letterboxing, HDR and VSync changes. [Pacing transitions][custom]
3. Require zero visible normal frames or reset copies while active, including startup and recovery. Every visible output must be a verified interpolation or a hold of the last verified image. Test startup and recovery for fallback flashes. Require continued game progress and no GPU stalls. Repeat on Vulkan and each 4.x provider before claiming coverage. AMD lists [sample UI crashes on Nvidia GPUs][issues] as a known issue.

[config]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/include/ffx_framegeneration.h#L110-L125
[control]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Samples/Upscalers/FidelityFX_FSR/internal/fsrapirendermodule.cpp#L675-L677
[assignment]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Samples/Upscalers/FidelityFX_FSR/internal/fsrapirendermodule.cpp#L1814-L1855
[sched]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp#L1994-L2017
[shader]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation.h#L175-L190
[color]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L352-L368
[present]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp#L2182-L2228
[dispatch]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp#L1922-L1956
[guide]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L124-L141
[provider]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/internal/ffx_provider_fsr3framegeneration.cpp#L428-L466
[nosc]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Samples/Upscalers/FidelityFX_FSR/internal/fsrapirendermodule.cpp#L1752-L1762
[custom]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md#L206-L229
[legacy]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/ffx-api/include/ffx_api/ffx_framegeneration.h#L111-L117
[legacydx]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/sdk/src/backends/dx12/FrameInterpolationSwapchain/FrameInterpolationSwapchainDX12.cpp#L1448-L1472
[version]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L42-L48
[scversion]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md#L62-L74
[inputs]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/include/ffx_framegeneration.h#L225-L250
[ml]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-ml.md#L55-L82
[vksched]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/vk/FrameInterpolationSwapchainVK.cpp#L2195-L2219
[vkpresent]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/vk/FrameInterpolationSwapchainVK.cpp#L2552-L2578
[composition]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp#L1858-L1875
[first]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/internal/ffx_frameinterpolation.cpp#L1011-L1025
[reset]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/internal/ffx_provider_fsr3framegeneration.cpp#L590-L627
[setup]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_setup.h#L28-L37
[label]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp#L662-L668
[ui]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L214-L225
[callback]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/include/ffx_framegeneration.h#L79-L89
[disabled]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L261-L268
[shutdown]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L373-L395
[sync]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L411-L423
[sr]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation.md#L31-L51
[sc]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/framegeneration/fsr3/dx12/ffx_provider_fsr3framegenerationswapchain_dx12.cpp#L31-L33
[scchoice]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md#L3-L10
[query]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/getting-started/ffx-api.md#L160-L169
[rates]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md#L302-L310
[debug]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#L560-L566
[markers]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/docs/samples/super-resolution.md#L73-L77
[issues]: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/readme.md#L49-L53
