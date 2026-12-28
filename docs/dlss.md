# DLSS feasibility and evidence

Reviewed 28 December 2026. Facts below come from public SDK documents, headers, sample code and one identified field report. Timings are vendor estimates. No project runtime measurements exist.

## What makes direct NGX viable

Use [NVIDIA DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16), tree [9981c63](https://github.com/NVIDIA/DLSS/tree/9981c6350dc58c0ce21f024fd65e31e851c31689). The bundled [DLSS-FG Programming Guide][fg] says **310.7.0, June 2026** on its cover. Page numbers below use printed numbers, one behind PDF viewer indexing. Use headers from the pinned build for spelling and signatures.

| Question | Source finding | Consequence |
| --- | --- | --- |
| Where does interpolation run? | [Guide][fg] pp. 2–3, 17–19. A stateful feature combines consecutive rendered colors with engine motion, depth and camera information. One evaluation generates one intermediate. | Continue rendering and evaluating in order. Hiding a source frame saves no simulation or rasterization work. |
| Can we access it separately? | [D3D12 helper lines 31–82][d3d] binds required `pOutputInterpFrame` and optional `pOutputRealFrame`. [Guide][fg] p. 21 describes the latter as a copy with possible debug additions. | Leave real output null. Use distinct offscreen input and candidate textures. Omitting the real texture alone gives no display guarantee. |
| Who decides what reaches the monitor? | [Guide][fg] pp. 23–24 assigns presentation and pacing to the application. Its normal integration presents generated images then the retained real image. | The host can try selecting only generated images. This departs from the documented sequence. Verify behavior and discuss support with NVIDIA before shipping. |
| How do we reject a disguised original? | [Guide][fg] pp. 102–103 and [parameter definition][disable]. The algorithm writes nonzero to byte zero when interpolation is disabled and zero otherwise. A disabled evaluation copies the input backbuffer. | Require a freshly written zero **for this evaluation** plus valid history, success and GPU completion. A successful return only means work was recorded. |
| When do copies occur? | [Guide][fg] pp. 21, 102–103. First call implicitly resets. Explicit resets and detected scene changes can trigger copying. The `AsyncCreateEnabled` entry also documents copies during allocation. | Force synchronous creation, reset explicitly on discontinuities and reject flagged copies even without a host reset. |
| Can part of a frame be real? | [Guide][fg] pp. 37–39 and [extent flags][extent]. Source pixels can be copied outside a subrectangle. UI recomposition can add separately rendered elements. | Use the complete frame and no UI for the proof. Scope future UI promises separately. |

This is a documented signal for SDK-declared fallback. It cannot prove what a proprietary model did internally, nor guarantee that a broken driver reports truthfully. A visual challenge scene and independent capture check that assumption.

## Streamline flag investigation

NVIDIA recommends Streamline for normal integration. [Streamline v2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16), tree [625db07](https://github.com/NVIDIA-RTX/Streamline/tree/625db07d4bca5abc67d781c42af7e7fb0761f1b6), declares [`sl::DLSSGFlags::eShowOnlyInterpolatedFrame`][slflag]. Its [2.4.10 changelog](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/changelog.txt#L576-L577) mentions a memory fix involving this flag. These establish that the option exists.

Three findings prevent using it as the safety check.

1. The [Streamline guide][slguide] §13 says the standard pacer always presents the real frame and may drop an interpolated frame. It gives no exception contract for this flag on resets, pauses or late frames. Sections 6, 12 and 20 describe automatic disabling, DXGI transitions and scene changes.
2. [Issue #140](https://github.com/NVIDIA-RTX/Streamline/issues/140), filed 27 November 2026 and open with no replies when reviewed, reports D3D12 production x64 2.14.16.0 still displaying the original with this flag set. Both the options call and status were successful. This is one user's observation, unconfirmed here. Check for a fix when updating.
3. The [state structure][slstate] reports a count since the previous query. It has no corresponding per-output disable buffer. A count of one could be a single real frame. The [plugin is distributed prebuilt](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/README.md). Modifying its internals is outside the plan.

### Optional reproduction in NVIDIA's sample

Use a separate checkout of [Streamline Sample 94da85b][sample]. Its README calls for CMake 3.20+, Windows SDK 10.0.22000+, Vulkan SDK 1.2.198.1+, Vulkan-capable DXC, recursive submodules and the SDK under `streamline/`. Select `USE_SL=1` and run the D3D12 path. The sample's experimental NGX-only switch does not implement direct DLSS-FG.

In [StreamlineSample.cpp lines 760–822][sampleapp], preserve all existing flags, set fixed `eOn`, choose 2× (`numFramesToGenerate = 1`) and OR in the flag for the experimental run only. Keep the mouse off its UI because that branch switches FG off. Follow the [wrapper forwarding path](https://github.com/NVIDIA-RTX/Streamline_Sample/blob/94da85b6594e6c5109e84f995f5969811014c71f/src/SLWrapper.cpp#L685-L701). Keep the sample's resource tagging and Reflex integration. Match the feature frame token to the present markers. Check [signature verification](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuide.md#211-security) before loading the interposer.

Compare FG off, normal FG and flag-on with identical camera motion. Record DLL versions, flags, return codes, status, one state query per source interval and synchronized final capture. Test resets, UI hover and slow frames. Any real output disqualifies this path. Even a clean short run needs evidence of fallback behavior before considering it for strict mode. Use this experiment to characterize existing games, never as the audience output by default.

## Why filtering captured games fails

Suppose a normal sequence is G₁, R₁, G₂, R₂, G₃, R₃. If G₂ drops, odd positions become G₁, R₂, R₃. A simple parity filter leaks the next two originals. Variable generation counts, resets and display drops independently break the assumption. Filtering application calls to Present can discard the input the plugin needs before it generates anything. See [Streamline §§5, 6, 13][slguide].

[Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) supplies desktop images, update information and pointer data. It offers no game depth, motion field or NGX disable signal. Pixel similarity fails on static scenes. A video from an arbitrary game therefore does not establish provenance. An authorized game integration that exports the matching generated texture, validity and synchronization data could support a viewer. That is a per-game integration.

## Expected rate, spacing and cost

Let **B** be the measured completed source frames per second with FG active and **k** the requested intermediates per pair. Over N consecutive inputs from cold start there are at most `k × (N − 1)` generated candidates. Every discontinuity costs another usable pair. Steady-state generated capacity approaches `k × B` before rejection, pacing and monitor limits. Source simulation still updates at B.

| Nominal FG setting | k | At B = 60, conventional images/s | Generated-only candidates/s | Ideal source-time gaps with endpoints omitted |
| --- | ---: | ---: | ---: | --- |
| 2× | 1 | 120 | 60 | 16.67 ms |
| 3× | 2 | 180 | 120 | 5.56, 11.11 ms |
| 4× | 3 | 240 | 180 | 4.17, 4.17, 8.33 ms |
| 5× | 4 | 300 | 240 | 3.33, 3.33, 3.33, 6.67 ms |
| 6× | 5 | 360 | 300 | four 2.78 ms gaps, then 5.56 ms |

Derived for uniform interpolation phases `j/(k+1)`, steady input and no skips. Gaps describe represented scene time. Dropping each endpoint doubles the cross-pair gap for k > 1. Spacing every image evenly on the monitor can make motion speed uneven. Start at 2×, which leaves evenly spaced midpoints. The midpoint represents a scene about 8.33 ms behind the newest 60 Hz input even before evaluation, synchronization, queuing or scanout. Measure input latency independently.

The [bundled guide][fg] discusses up to 4× while the [DLSS 4.5 developer page](https://developer.nvidia.com/rtx/dlss/get-started) advertises up to 6× on supported products. Do not infer direct NGX support for a multiplier from marketing. Use [the queried maximum and one-based indices][multi]. Turn off driver overrides and dynamic multipliers for reproducibility.

NVIDIA's [reference costs][slguide] §1.1 and [guide][fg] p. 4 are useful for sizing. These exclude this project's extra copies, waits and validation.

| Resolution | RTX 4090 2× | RTX 5080 2× / 4× | RTX 5090 2× / 4× | Estimated FG VRAM |
| --- | ---: | ---: | ---: | ---: |
| 1080p | 1.35 ms | 1.45 / 2.43 ms | 1.07 / 1.78 ms | 218 MB |
| 1440p | 1.78 ms | 2.04 / 3.61 ms | 1.46 / 2.48 ms | 384 MB |
| 4K | 2.77 ms | 2.84 / 5.25 ms | 1.72 / 3.32 ms | 598 MB |

For 1080p, two RGBA8 textures, a 32-bit depth resource and RG32F motion total about 39.6 MiB before alignment, swap buffers, readback, capture and driver allocations. Reuse existing engine inputs where lifetime permits. Measure actual memory and compare against `NGX_D3D12_ESTIMATE_VRAM_DLSSG` in the [helper header][d3d].

## Before distribution

Review the pinned [NVIDIA RTX SDK license](https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt), particularly §§1–4 and supplement §§1, 3–7. Keep vendor code, DLLs and assets out of this research repo. Use official SDK packages locally. Check authorized users, NVIDIA GPU use, redistribution terms, required notices and marks, cloud limitations and commercial notification via [NVIDIA's form](https://developer.nvidia.com/sw-notification). Follow the [RTX UI checklist](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/RTX%20UI%20Developer%20Guidelines.pdf) for Reflex and hardware scheduling. Use release binaries for distribution. Recheck behavior after driver or over-the-air updates.

Use documented interfaces and authorized game builds. Check game, modding and anti-cheat terms before testing any third-party title. Do not patch proprietary binaries, bypass protections or ship development tools. Get vendor clarification on the unusual presentation order, Reflex requirements and branding before describing a public release as supported.

[fg]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-FG%20Programming%20Guide.pdf
[d3d]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_helpers_dlssg_d3d.h#L31-L82
[disable]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L118-L123
[extent]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L303-L331
[multi]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L350-L365
[slflag]: https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/include/sl_dlss_g.h#L33-L53
[slstate]: https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/include/sl_dlss_g.h
[slguide]: https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md
[sample]: https://github.com/NVIDIA-RTX/Streamline_Sample/blob/94da85b6594e6c5109e84f995f5969811014c71f/README.md
[sampleapp]: https://github.com/NVIDIA-RTX/Streamline_Sample/blob/94da85b6594e6c5109e84f995f5969811014c71f/src/StreamlineSample.cpp#L760-L822
