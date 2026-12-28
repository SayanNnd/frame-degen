# Frame generation modes

**All fixed DLSS modes are in scope.** NVIDIA lists 2× through 6× including 5× in its [RTX UI Developer Guidelines, pp. 3–6][ui]. The [NVIDIA App release notes][app] also name 5× and 6×. The [direct NGX guide][fg] describes a smaller maximum in its overview, then defines a runtime maximum on pp. 14 and 117–118. Treat the runtime value and per-mode tests as decisive for this build.

## Menu and evaluation mapping

| Setting | GeForce baseline per NVIDIA | `multiFrameCount` | `multiFrameIndex` calls in order | Maximum new viewer images per pair | Ideal phases within the pair |
| --- | --- | ---: | --- | ---: | --- |
| Off | Any | — | None | 0 | Viewer hidden or closed |
| 2× | RTX 40 or 50 | 1 | 1 | 1 | ½ |
| 3× | RTX 50 | 2 | 1, 2 | 2 | ⅓, ⅔ |
| 4× | RTX 50 | 3 | 1, 2, 3 | 3 | ¼, ½, ¾ |
| 5× | RTX 50 | 4 | 1, 2, 3, 4 | 4 | ⅕, ⅖, ⅗, ⅘ |
| 6× | RTX 50 | 5 | 1, 2, 3, 4, 5 | 5 | ⅙, ⅓, ½, ⅔, ⅚ |

Phase fractions are a model for pacing tests. Measure actual positions. Always identify the selected mode separately from measured output. Example UI text — **6× · up to 5 generated images per pair · originals hidden**. Keep the selector in a control surface outside the audience view.

### Resolve capability on the active adapter

1. Require successful device setup, HAGS, Reflex, NGX initialization and positive [FrameGeneration availability][caps]. If any check fails, leave only Off usable. Report the exact failure and log the driver requirement fields.
2. Read [`NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax`][count] as an unsigned count of generated images. With confirmed FG support, a missing key or a value below one means single generation only per [guide][fg] p. 118. Treat other query failures as errors. Never infer support from the GPU name alone.
3. For each fixed multiplier M in 2 through 6 require `M − 1 ≤ maxGenerated`. Keep higher entries disabled and explain the limit. A max of 3 permits 2×, 3× and 4×. A max of 5 permits all five. A larger future max still only enables this matrix. Reject invalid saved or external selections. Never silently downgrade, duplicate a generated frame to simulate a higher mode or reinterpret an original as generated.
4. Distinguish **available to test** from **verified for viewers**. Verify every enabled mode on the active hardware, driver, loaded runtime and output configuration in a private test. If a 6×-capable card reports only 3 via direct NGX, record that discrepancy. Test the current official driver/SDK and ask NVIDIA which runtime exposes 5. Do not force the parameter.

### Execute a pair

Freeze the mode, source ID, camera data, resources and input timestamps for the entire pair. With `k = M − 1`, call [`NGX_D3D12_EVALUATE_DLSSG`][eval] k times on the same feature, indices 1 through k. No extra endpoint call. No game simulation between indices. Advance source history once per completed batch. Keep reset asserted for a discontinuous input and reject its entire batch. Confirm reset behavior on hardware at each multiplier.

For the first correctness build, give each index its own candidate texture, disable buffer and readback location. Submit in order, wait on a fence covering the complete batch, validate all k results, then consume them in order. Reject the entire batch on any nonzero byte, missing result, stale ID or error. This conservatively trades latency for a simpler proof. The vendor's low-latency sequence on [pp. 23–24][fg] can present each result earlier. Evaluate that optimization only after per-index validity and resource lifetimes are proven.

A 6× batch at 1080p needs five RGBA8 candidate textures, about 39.6 MiB before alignment. The [2× memory example](dlss.md#expected-rate-spacing-and-cost) already counts one. Additional batches in flight multiply this cost. Do not allow presentation to overwrite a slot while the GPU still reads it.

### Pacing and changes

Begin with a deterministic 60 Hz source timeline and a display fast enough for the selected test. The 6× case generates up to 300 unique outputs/s. A 144 Hz display cannot show all 300 as distinct full refreshes. Prove generation counts separately from displayed counts. If necessary slow the test simulation, retain real timestamps and disclose the lower base rate.

For a controlled comparison use `sceneTime = tPrevious + j × (tCurrent − tPrevious) / M`. Schedule against that timeline plus one fixed measured delay large enough for the batch to be ready. Present each selected image at the first available refresh at or after its target. When multiple candidates are due, take the newest due verified image, count older ones as dropped and preserve monotonic order. Expire queued candidates at resets and mode changes. Preserve the double gap across pairs for this baseline. Compare equal-interval pacing separately with the motion test in [validation](validation.md). Log stalls and lateness. Never accumulate an unbounded queue or report panel repeats as new output.

Apply a mode change only at a source boundary. Stop publishing, invalidate queued results, hold the last displayed image while the surface remains valid, drain GPU work, resize slot storage and recheck support. Start a new history epoch with a reset batch. For Off, a failed switch or surface replacement, hide the viewer and report status in the controls. Reveal it again only with verified output. Test every ordered transition, including Off, under load.

## Auto and Dynamic

Track these as distinct vendor modes. [Streamline §§6.2–6.5][sl] says Auto can stop interpolation and Dynamic chooses the count, ignoring the fixed setting. Dynamic requires checking `bIsDynamicMFGSupported`. The guide cites D3D12, multi-frame support and driver 595.41 or newer. Its optional FPS target behaves differently with VSync. [NVIDIA's UI guidance][ui] associates Auto with GeForce RTX 40 and Dynamic with RTX 50.

Keep Auto and Dynamic disabled for strict output until the direct NGX path can verify each generated image in these modes. A custom adaptive count would need separate testing and labeling. Neither Auto nor Dynamic substitutes for any required fixed setting. FSR needs its own provider limits.

[ui]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/RTX%20UI%20Developer%20Guidelines.pdf
[app]: https://www.nvidia.com/en-us/software/nvidia-app/release-highlights/
[fg]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-FG%20Programming%20Guide.pdf
[caps]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L48-L52
[count]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_defs_dlssg.h#L350-L365
[eval]: https://github.com/NVIDIA/DLSS/blob/v310.9.16/include/nvsdk_ngx_helpers_dlssg_d3d.h#L66-L90
[sl]: https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md
