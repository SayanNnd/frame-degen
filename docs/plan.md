# Two modes and their roadmaps

Frame Degen offers two ways to get source frames from an installed game. The user picks one in the app. Both end in the same generated-only viewer.

| | Window | Injector |
| --- | --- | --- |
| Source | Captures one game window from outside the process | A module inside a D3D12 game shares its buffers |
| Motion | Estimated from two captured pictures | The game's own vectors, checked against the picture |
| Depth | Flat | The game's scene depth |
| Camera | Assumed still, all motion is in the vectors | Recovered from the game's constants where possible |
| Interface | Part of the picture, can smear | Can be left out when the game exposes a picture before UI |
| Reach | Windowed or borderless games that Windows can capture | One rendering API and engine family at a time |
| Risk | No change to the game | Single-player only. Can crash a game or trigger anti-cheat |
| Order | Build now | Later, after Window works. No injector code exists yet |

## Shared parts

* **Generator** — the same direct NGX path at 2×, described in [the implementation contract](integration.md). Frame Degen runs DLSS itself in both modes. It never filters another program's output.
* **Admission** — the same [policy](integration.md#single-safe-route-to-the-viewer). Consecutive sources, seeded history, completed fence and a zero disable byte are all required.
* **Viewer** — the same single write path. It can only copy an admitted candidate, and holds the last one otherwise.
* **Guarantee** — the viewer presents generated images only. Input quality changes how good those images look, not which images are allowed. The game's own window still shows its normal frames, so they are visible whenever the viewer is hidden.

## Window mode

Path: Windows Graphics Capture of one window, copy to D3D12, crop to the client area, motion estimation in our own compute shader, flat depth, DLSS 2×, admission, viewer. Capturing a single window means that the viewer cannot capture itself.

| Milestone | Pass condition |
| --- | --- |
| W1 Estimated inputs, passed | In the lab scene, at least 95% of estimated vectors on the object and the background are within 1 px of the known motion. DLSS 2× with estimated motion and flat depth passes the hidden pixel check. |
| W2 Capture, passed | A test window of our own, placed off screen, is captured and passes the same pixel check end to end. A repeated picture is not treated as a new source. |
| W3 Usable viewer, built but not tried | The viewer covers the game, lets input through, takes no focus, hides when the game loses focus and closes when the game closes or changes size. |
| W4 Real games | The user tries borderless single-player games. Record game, resolution, source rate, holds and visible faults. |
| W5 Speed and latency | Measure processing time per source and added latency. Replace the blocking path only if the measurements call for it. |
| W6 3× to 6× | Only after W4, and only up to the count that the runtime reports. See [modes](modes.md). |

**Limits**

* At 2× there is one generated image for each source pair, so the viewer shows about as many images per second as the game renders. Hiding the originals does not raise the rate.
* An image can appear only after the next source frame has arrived. This adds at least one source interval plus processing. Fast games will feel slower.
* Estimated motion fails on thin objects, transparency, particles, repeated patterns, areas that become uncovered, and very fast movement. Flat depth gives DLSS no help at object edges.
* The HUD, subtitles and crosshair are part of the picture and can wobble or smear.
* Exclusive fullscreen, protected content and HDR output are not supported at first. Use borderless or windowed mode.
* Requirements stay the same as for the lab: a supported RTX GPU, HAGS and Reflex.

**Licences** — our own code on Windows and NVIDIA SDK interfaces. [Veyra](https://github.com/Likely7/Veyra-NRVideo) reports the same general approach, which suggests that it can work. It is GPL-3.0, so no code is copied or ported from it. [Win32CaptureSample](https://github.com/robmikh/Win32CaptureSample) is MIT. Any part taken from it must keep its notice, and none is used so far. NVIDIA Optical Flow could later replace our estimator, but its SDK is a separate download with its own licence and has not been adopted.

## Injector mode

Planned. This section is based on reading parts of the source of [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker) at `e9ac94c` and the smaller [dx12-dlss-framegen-injector](https://github.com/gtfhtngy/dx12-dlss-framegen-injector) at `760c506`, both MIT. Neither was run.

What their source shows:

* **Depth** — watch depth views, clears and draws. The scene's depth is chosen among targets with the output's shape, mainly by how much is drawn into it. A flat one is rejected.
* **Motion** — two-channel targets of the scene's size are candidates. Units, sign and jitter differ between engines, so vectors must be checked against how the picture moved.
* **Camera** — search constant buffers for projection and clip-to-previous-clip matrices. The smaller project does this for known Unreal Engine layouts. MFG Unlocker can fall back to a synthetic camera with all motion in the vectors.
* **Feeding DLSS** — both start Streamline inside the game and generate at the game's Present. Frame Degen would not. It would share copies with our viewer process, which keeps the generated-only rule in one place and avoids the [reported Streamline flag problem](dlss.md#streamline-flag-investigation).

Proposed shape: a small D3D12 module loaded beside the game. It copies depth and motion where the game's own barriers state which state they are in. At Present it copies color on the game's queue, then signals a shared fence with frame number, size, camera and reset. The viewer opens the shared textures, runs DLSS and admits results exactly as in Window mode.

| Milestone | Pass condition |
| --- | --- |
| I1 Transport | Our own hidden D3D12 sample shares known color, depth and motion with the viewer process. The pixel check passes and either process can exit without hanging the other. |
| I2 Discovery | In that sample, with decoy targets present, the module finds the right depth and motion without being told. |
| I3 Checked motion | Wrong sign, scale or stale vectors are detected and replaced by Window mode's estimator. |
| I4 First game | The user tries one offline single-player D3D12 game. Image quality is compared with Window mode on the same scene. |
| I5 Camera and picture before UI | Matrices pass a reprojection check. The interface stays still in generated images. |
| I6 More engines | One game per engine family is recorded as working or not. D3D11 and Vulkan are separate decisions. |

**Limits** — offline single-player only. The module refuses to load when it recognises anti-cheat, and never hides from it. No GPU spoofing and no unlocking of modes that the runtime does not report. Every engine update can break discovery.

**Licences** — MIT parts may be reused in small amounts if the copyright and licence text stay in this repository and the origin of each file is checked. MFG Unlocker's embedded Intel XeSS shader programs are not under MIT and must not be taken. No binaries from either project are used.

## Selector

The app asks for a mode at startup. `--mode lab` or `--mode window` skips the question. Injector is listed as planned and cannot be started until I1 to I3 pass.

## Next

State on 30 December 2026. Window mode works at 2× in hidden tests with real DLSS, including restarts when the window changes. The viewer has never been seen over a real game.

Remaining work, in this order:

1. Run the [on-screen tests](testing.md), at least the quick set, and fix what fails.
2. Add 3× to 6×. The test GPU reports support for all of them. Resume in `src/main.cpp`: `kMode`, `generate()`, `finishSource()` and `present()` handle one image per pair. Each index needs its own candidate, disable buffer and readback, and the images need even pacing. `src/policy.h` and `src/verify.h` already accept every multiplier. `src/dlss.cpp` takes the count and index. See [modes](modes.md).
3. Start Injector mode with I1 above, against our own hidden D3D12 sample only. No code exists yet and the selector refuses it.
4. Make a first release after the on-screen tests pass. Choose a licence first, the repository has none.

Known issues:

- HDR and exclusive fullscreen only give a message. These messages have not been triggered in a test.
- Depth is flat and motion is estimated, so edges and the interface can smear.
- `src/motion.h` uses one threshold for scene cuts, so dark cuts may pass.
- CI does not compile or test the DLSS code.
