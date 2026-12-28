# Proving that only interpolated game frames reach viewers

This is a test plan. No runs have been performed. A passing result requires both **zero leaked endpoints** and **observable, correctly ordered intermediate motion**. Being unable to classify a frame blocks a pass.

## Define the evidence

Track four separate counts. The renderer completes source frames. NGX evaluates candidates. The host admits a subset for presentation. The display shows some of those presents, possibly for multiple refreshes. A successful API call or an FPS counter alone cannot prove the viewer saw the intended image.

1. **Host trace** — identify which resource actually feeds each viewer write. Record the matched source pair, index, epoch, GPU completion and disable byte. Inspect the final GPU commands on selected frames with [PIX GPU captures](https://devblogs.microsoft.com/pix/gpu-captures/) where supported. Verify no later pass overwrites the viewer. Repeat outside capture because tracing changes timing.
2. **Lossless image evidence** — during a short instrumented run save pre-FG source images, each candidate and the final backbuffer just before Present. Read back after the correct fence and compare only active pixel bytes, excluding row padding. In SDR with identical formats, expect an exact match between each viewer image and the admitted candidate or the black clear. Compare against both endpoints separately.
3. **Independent output evidence** — capture the actual viewer at full refresh where possible, ideally over a separate display capture device. Match motion and cut events to the host trace. Disable overlays, video interpolation, variable refresh, scaling and tone mapping for the baseline. Verify the capture path itself does not skip, duplicate or synthesize images. If capture samples more slowly than display, report the coverage gap. Never claim a full-output check from a lower-rate recording.

Use a separate private diagnostic run for original-only and conventional FG controls. Keep these paths out of the generated-only viewer. Add a deliberate original to a saved test sequence and verify the analyzer catches it. Also test an all-black sequence, duplicated indices and shuffled frame order.

## Deterministic scene

Render a high-contrast textured rectangle on a textured background, with known hardware depth and a fixed camera. Move right by 60 pixels per source frame. Supply object motion (−60, 0) inside the rectangle and valid zero background motion. Avoid edges and occlusions while measuring the center. Reset on wrap. Keep HUD and post-processing off. Then repeat with camera motion and a foreground occluder to expose disocclusion artifacts.

For a single pair moving from x = 300 to x = 360, expected center positions under uniform interpolation are below. These are analytical targets, with no claim of exact model output.

| Mode | Expected X coordinates of intermediates | Forbidden endpoint positions |
| --- | --- | --- |
| 2× | 330 | 300, 360 |
| 3× | 320, 340 | 300, 360 |
| 4× | 315, 330, 345 | 300, 360 |
| 5× | 312, 324, 336, 348 | 300, 360 |
| 6× | 310, 320, 330, 340, 350 | 300, 360 |

Measure center by segmenting the rectangle in a stable interior band. Flag each endpoint match, ambiguous center, non-monotonic step or duplicated candidate for inspection. Report error against the expected phase and compare frame pixels. An exact source match during controlled motion fails qualification pending investigation. In a still scene, image equality is inconclusive. Use the [NGX signal and resource trace](integration.md#single-safe-route-to-the-viewer) for provenance. A source watermark alone can survive interpolation or be recomposited as UI.

## Tests before a GPU is available

Exercise the decision rules independently with synthetic results. For every fixed mode, start with a valid batch then corrupt each index in turn. Flip one condition at a time and require a full-batch rejection. Never reuse a previous zero when a write is missing.

| Input | Expected |
| --- | --- |
| FG unavailable, unsupported adapter or failed capability query | Off only, clear or close viewer |
| FG supported with maximum absent, 0, 1, 2, 3, 4 or 5 | Highest fixed setting respectively 2×, 2×, 2×, 3×, 4×, 5× or 6× |
| Out-of-range mode, corrupted persisted setting, stale max after adapter switch | Reject selection and explain |
| First input, explicit reset or new epoch with an apparently good zero | Black, establish history after completed evaluation |
| Valid pair, complete set of ordered zero results | Admit exactly M − 1 distinct candidates |
| Any disable value 1–255, missing write, map failure, submission failure or stale fence | Zero admissions |
| Device removed, timeout, index repeated, missing or out of order, old source ID, mismatched epoch | Zero admissions, no unsafe slot reuse |
| Mode switch while a batch is pending, then an old callback arrives | Clear, discard old results, seed new history |
| Reset batch followed by two healthy continuous inputs | Black once, then two accepted batches. No reset loop. |

## GPU qualification matrix

Record pass, fail or untested for **each** of 2×, 3×, 4×, 5× and 6×. Record unsupported separately with the exact capability reason. Cover at least one RTX 40 configuration, an RTX 50 configuration exposing all five intermediates and a negative control. Test both development and release DLLs. A mode tested at one multiplier establishes nothing about the others.

| Scenario | Exercise | Required observation |
| --- | --- | --- |
| Cold start | Launch directly into motion, log first evaluation and next valid pair | First input black. At least one complete batch with every expected phase visible on a sufficiently fast display. |
| Sustained motion | Run a controlled pan for 60 seconds per mode. Record three runs with identical input paths. | Actual new images progress. No unexpected endpoint matches, reordered phases or unexplained persistent black. |
| Reset copies | Force a reset on known input N. Compare its candidate to source N. Then change scene abruptly without a host hint in a private diagnostic run. | Explicit reset always suppressed. Record whether automatic detection fires. Every nonzero flag suppresses the batch. Never rely on automatic detection for known cuts. |
| Lifecycle | Pause, menu, movie, load, focus loss, minimize, restore, resize, toggle output mode and change monitor | No direct game path. Black or closed until a newly verified pair arrives. |
| Mode transitions | Exercise every directed change between Off and all supported modes, plus every fixed-to-fixed change. Six supported states give 30 directed changes. Switch mid-batch under load. | No cross-mode results, stale texture, latency-marker mismatch or source exposure. |
| Failure injection | Skip a status write, fail evaluation at each index, withhold a fence, simulate device removal, force a failed Present | Reject before output. No resource reuse before completion, hangs or fallback to game presentation. |
| Pacing | Test stable and variable source times, CPU/GPU stalls, refresh below and above candidate rate | Account for every rejected, late, dropped and repeated frame. No old batch appears after a newer one. |
| Integration quality | Thin geometry, particles, fast pans, transparency, low light, disocclusion, static image and camera teleport | Separate artifacts and ghosting from real-frame leaks. Attach representative captures. |

## Measurements and handoff

Use [PresentMon v2.6.1 console](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md) alongside application logs. Example for a future executable named `FrameUngen.exe` in a writable capture directory.

```powershell
PresentMon.exe --process_name FrameUngen.exe --timed 60 --terminate_after_timed --qpc_time --track_frame_type --output_file viewer.csv
```

Keep dropped rows. Filter using process and `SwapChainAddress`. Align QPC timestamps with the host log. `DisplayedTime` of NA indicates a present that did not display. Frame-type tracking depends on application or driver instrumentation. A host that copies an NGX result into its own swap chain can appear as ordinary application rendering. Do not infer provenance from `FrameType`. Also account for [PresentMon's HAGS timing limitations](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README.md).

Store these artifacts per run outside version control.

* **Manifest** — build commit, OS, GPU and adapter ID, driver, HAGS, active DLL path/version, NGX API version, Reflex status, overrides, mode, maximum, resolution, format, refresh, VSync, capture method and clock frequency.
* **Per-index trace** — epoch, source pair IDs and timestamps, requested M, count, index, reset reason, evaluation result, texture ID, status slot and serial, expected and completed fence, raw first byte, acceptance decision and reason.
* **Viewer trace** — QPC timestamp, swap-chain ID, backbuffer index, source pair and index or black, scheduled time, actual Present result, display duration, dropped/repeated status and matching capture ID. Include separate counts of generated candidates and distinct images displayed.
* **Summary** — elapsed time, source FPS, candidates/s, admissions/s, displayed unique images/s, black intervals, disabled batches, source leaks, unknown frames, input-to-display latency if measured, median and p95/p99 display intervals, GPU evaluation time, CPU wait and peak VRAM. Report motion error and artifacts alongside performance. Use a hardware latency measurement for input-to-photon claims.

**Release decision** — require zero real-frame exposures, zero unclassified viewer writes, complete positive motion evidence, recovery from every planned reset and no unresolved D3D12 validation errors. A run with missing evidence stays unverified. Keep the [mode table](modes.md) explicit about which hardware combinations remain untested.
