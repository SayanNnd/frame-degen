# Frame Degen

Frame Degen aims to show only AI-generated intermediate frames from games. The first target is NVIDIA DLSS Frame Generation on Windows with Direct3D 12. AMD FSR support is planned.

## How it works

The game renders source frames offscreen and supplies color, depth, motion vectors and camera data to DLSS. A single presentation path controls the viewer’s swap chain. The viewer opens on the first verified intermediate image. If generation skips a frame, the last verified image stays visible until the next one is ready. The viewer never selects the game’s color buffer.

NVIDIA’s [DLSS-FG guide, printed pp. 21–24 and 102–103](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-FG%20Programming%20Guide.pdf) describes how direct NGX gives the host an interpolated texture, an optional real texture and a per-evaluation disable signal. **When interpolation is disabled, the interpolated texture contains a copy of the real frame.** Reading the signal is essential. Frame Degen omits the rendered frames from NVIDIA’s usual alternating sequence. See the status below for what has been tested on hardware.

## What people would see

```text
Game simulation     R0          R1          R2          R3 (cut)    R4
NGX result          copy R0     G0.5        G1.5        copy R3     G3.5
Disable byte        1           0           0           1           0
Viewer              hidden      G0.5        G1.5        hold G1.5   G3.5
```

Illustrative sequence, assuming interpolation resumes immediately after the cut. R is a rendered endpoint. G is an intermediate between two consecutive endpoints. Only the bottom row reaches the audience. At the cut, the viewer holds G1.5 for one extra interval. This can look like a brief pause. No original menus, loading screens, HUD or debug overlays appear in the first version. Keep controls and diagnostics outside the viewer. A later streaming version can keep a separate player view if capture selects only the verified viewer.

The promise concerns **which frames are shown**. DLSS can reuse pixels, reconstruct a static image exactly or composite UI. No evidence here supports a claim that every pixel is newly invented. Super Resolution, Ray Reconstruction and DLAA alone produce no eligible midpoint. NVIDIA [distinguishes these features](https://developer.nvidia.com/rtx/dlss/get-started).

## Required DLSS options

Include **2×, 3×, 4×, 5× and 6×**. Each label uses the conventional DLSS multiplier. After excluding the rendered endpoint these yield up to **1, 2, 3, 4 and 5** intermediate images per pair respectively. Show unavailable options disabled with the actual capability or validation reason. See [mode selection and pacing](modes.md). Prove 2× first, then complete every supported multiplier before declaring the DLSS work done.

## Build and run

Needs Windows 11 x64, Visual Studio 2022 with the C++ workload, a Windows 11 SDK and CMake 3.21+. Run from the repository root.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

That build contains no DLSS. It runs the admission tests and exercises the viewer path with **synthetic images, which are not DLSS output**. Tests never show a window.

For DLSS, obtain [DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) yourself, keep it outside this repository and configure a Release build. Reflex comes from the installed NVIDIA driver, so no NVAPI download is needed. `NGX_RUNTIME` selects the `dev` or `rel` DLL copied beside the executable.

```powershell
cmake -S . -B build-dlss -G "Visual Studio 17 2022" -A x64 -DNGX_SDK_DIR=C:/sdk/DLSS -DNGX_RUNTIME=dev
cmake --build build-dlss --config Release
build-dlss/Release/FrameDegen.exe --capability
build-dlss/Release/FrameDegen.exe --verify 600 --trace trace.csv
```

### Try Window mode on a game

Use an offline single-player game in borderless or windowed mode, with HDR off. Start the game, then run the DLSS build and press `1`.

```powershell
build-dlss/Release/FrameDegen.exe
```

Pick the game's number and switch to the game. The viewer covers the game while the game is in front and lets mouse and keyboard through. `Ctrl+Alt+F9` switches between the game's own picture and 2×. `Ctrl+Alt+F8` switches the stats meter. `Ctrl+Alt+F10` quits. Windows draws a yellow border around the captured window. To skip the questions, use `--window "part of the title"`.

The viewer starts again by itself when the game changes size, and hides while the game is minimized or behind another window. When no image can be shown for a second, it hides until images return, so the game is never stuck behind a frozen picture. It ends when the game closes. The console says when HDR is on or when the game seems to use exclusive fullscreen.

Expect more delay than normal play, and about as many images per second as the game itself renders. The [limits](plan.md#window-mode) explain why. **How the viewer looks over a real game has not been tested yet.** Use the [on-screen tests](testing.md) for that. Remaining work is under [Next](plan.md#next).

| Command | Purpose |
| --- | --- |
| `FrameDegen.exe` | Asks for a mode: Window, Injector (planned, cannot be started) or Lab. Exits with code 2 and the reason when any requirement fails. |
| `--mode window`, `--mode lab` | Skip the question. |
| `--window NAME`, `--list-windows` | Choose the game by part of its title or by the handle from the list. |
| `--capability` | Adapter, driver, HAGS, Reflex, NGX and mode report. |
| `--estimate` | Lab with estimated motion and flat depth, as in Window mode. Reports the share of wrong vectors. |
| `--synthetic` | Lab with synthetic images, cuts and injected faults. Add `--warp` for the software adapter. |
| `--verify N` | Run N source frames without a window and compare pixels just before Present. Exits with code 1 on a fault. Add `--show` to see it, Lab only. |
| `--no-meter` | Start without the stats meter. |
| `--trace FILE`, `--debug-layer` | CSV line per source frame, with the meter's numbers. D3D12 validation, which needs the Graphics Tools feature. |

Keys in the Lab viewer or in the console are `0` Off, `2` 2×, `p` pause, `c` forced cut, `m` meter and `q` quit.

### Stats meter

The panel in the top left corner is on by default. Start with `--no-meter` to leave it out. It is drawn on an approved image just before Present, so DLSS never sees it. Rates and times cover the last two seconds, and the text changes about four times a second, also while the last image is held.

| Line | Meaning |
| --- | --- |
| Real | New source frames per second, captured from the game or rendered by the Lab. Repeated pictures do not count. This can be lower than the game's own rate. |
| AI | Different generated images presented per second. |
| Total | Real + AI, the number that ordinary frame generation would show. **Real frames are counted here but never displayed.** |
| Displayed | What Frame Degen sends to the display. At 2× this is the AI rate. |
| Held | Sources that gave no new image, split into cuts, images rejected by the generator and failed generations. |
| Pictures skipped, repeated | Older captures dropped for a newer one, and captures without a change. Windows does not report frames that it dropped itself. |
| Capture pickup | From Windows delivering the picture until Frame Degen takes it. |
| Present and wait | Drawing, Present and waiting for the display's turn. |
| Delay to Present | Estimate, from delivery until Present returns. The time before Windows delivers a picture and the display's own delay are missing. |

Values that are not measured show `n/a`. `--trace FILE` writes the same numbers for every source frame, without images or window titles.

**Status** — 2× passes the hidden pixel check with real DLSS on one configuration, in the Lab and with a captured test window. 3× to 6× are not implemented yet. The policy tests already cover all five.

| Item | Measured 30 December 2026 |
| --- | --- |
| GPU, driver | RTX 5050 Laptop, 621.24 (32.0.16.2124), HAGS on, `MultiFrameCountMax` 5 |
| Runtime | `nvngx_dlssg.dll` 310.9.16.0 |
| `--verify 3600` | 3443 generated images presented, 157 held on cuts, 0 source frames exposed, object within 5.5 px of the midpoint of each 60 px step |
| `--estimate --verify 600` | 573 presented, 27 held. 2.9% of the checked vectors were more than 1 px off, mostly beside uncovered background. Object within 12 px of the midpoint of each 60 px step |
| Window mode, 3000 captured frames of our own 1280×800 test window | 2915 presented, 85 held, 333 repeated pictures skipped. Object within 6 px of the midpoint. 14.5 ms on average from capture to Present returning, 28.5 ms at most |
| Window mode with changes, about 13 s | Resized twice, hidden, switched Off and back by hotkey messages, then closed. Restarted twice and ended cleanly |
| Processing time, same 600-frame Window test before and after a speed-up | 14.4 ms before, 9.4 ms after, both with the test's pixel checks. Most of the gain is cheaper checks. Motion estimate alone 2.3 ms before, 1.6 ms after |
| Meter, 600 captured frames | Real 29.0 and AI 28.5 per second, equal to a recount from the trace. Costs about 0.5 ms per image |
| Not covered | The viewer displayed over another window, capture from a physical display, latency, `dev` and `rel` runtimes compared, RTX 40, any real game |

## CI and releases

[The workflow](../.github/workflows/windows.yml) builds the version without DLSS and runs the tests on the software adapter for every push to `main` and every pull request. It has no GPU and no NVIDIA SDK, so **a green run never means that DLSS was tested**. It does not compile the DLSS path either. Run the DLSS build and `ctest --test-dir build-dlss -C Release` on an RTX PC before a release.

To make a release, push a version tag.

```powershell
git tag v0.1.0
git push origin v0.1.0
```

After the tests pass, the workflow creates a **draft** GitHub release with a zip and its SHA-256 checksum. Read it, then publish it by hand. The zip has no NVIDIA code, so only the Lab with synthetic images runs. Window mode needs a local DLSS build. Using the [SDK licence](https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt) means accepting it, and it restricts cloud use and sets notice, trademark and distribution terms. The repository owner must settle those before a DLSS build runs in CI or is shared. See [before distribution](dlss.md#before-distribution).

## Feasibility by target

| Target | Decision | Reason |
| --- | --- | --- |
| Small D3D12 renderer with source access | Build first | Direct NGX gives the application both output selection and a way to reject copies. |
| Game with engine source or a supported rendering plugin | Next | Must access pre-present color, depth, motion, camera history, scene resets and the final presentation path. See [game integration](integration.md#moving-into-a-game). |
| Game that already uses Streamline | Test separately | A matching flag exists. [Report #140](https://github.com/NVIDIA-RTX/Streamline/issues/140) says it was ignored on 2.14.16. No strict fallback guarantee found. |
| Installed game without source access | Two modes, see [the plan](plan.md) | Window mode captures the game and estimates motion. Injector mode would share the game’s own buffers. Other projects report that both work. Window mode works here with a captured test window. No game has been tried. |
| Another program’s generated output, or recorded video | No | Without the per-image interpolation status, dropping alternate frames can expose real ones. |
| AMD FSR | Later | [FSR integration](fsr.md) covers the generated-only option and fallback cases. Treat interpolation and machine learning as separate claims for each version. |

## Implementation roadmap

1. Follow the [DLSS design](dlss.md) and [integration requirements](integration.md). Target Windows x64, D3D12, one SDR window, fixed 1080p, one interpolated frame per pair. Keep the SDK external.
2. Test hidden startup, frame admission and holding the last verified image with synthetic inputs. Then render a moving object offscreen, integrate NGX and record the disable byte on the first frame, steady motion and forced resets. On unsupported hardware, finish the policy tests and report the GPU portion blocked. Never label a mock result as DLSS.
3. Run [the verification protocol](validation.md). Save the per-frame trace and a synchronized capture. Any original frame, fallback flash or failure to resume motion fails the test.
4. After passing at 2×, implement the full [mode matrix](modes.md) and integrate one source-accessible game scene. Test each supported multiplier and live changes. Keep the Streamline flag test optional. Leave UI compositing, recording features and FSR for later. No launcher, cross-vendor abstraction or replacement ML model is needed.
5. Bring installed games in through [Window mode first and Injector mode later](plan.md). Each has its own milestones and pass conditions.

**First milestone deliverable** — reproducible local build instructions, pinned SDK and driver details, capability report, passing safety tests and a short capture that demonstrates motion, a forced cut and recovery. Follow the [release checks](dlss.md#before-distribution) before packaging software.
