# Frame Ungen

Research and implementation brief for Claude · 28 December 2026 · No application or GPU benchmark yet

**Build a generated-only display for a game whose renderer we control.** Keep rendering every source frame offscreen. Give NVIDIA DLSS Frame Generation the game data it needs. Let exactly one piece of code write to the viewer's swap chain. It can show a verified intermediate image or clear to black. It can never choose the game's color buffer.

The strongest evidence is NVIDIA's [DLSS-FG guide, printed pp. 21–24 and 102–103](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-FG%20Programming%20Guide.pdf). Direct NGX gives the host an interpolated texture, an optional real texture and a per-evaluation disable signal. **When interpolation is disabled, the interpolated texture contains a copy of the real frame.** Reading the signal is essential. NVIDIA describes normal alternating presentation. Omitting the real half is our experiment. No hardware result or NVIDIA endorsement is implied.

## What people would see

```text
Game simulation     R0          R1          R2          R3 (cut)    R4
NGX result          copy R0     G0.5        G1.5        copy R3     G3.5
Disable byte        1           0           0           1           0
Viewer              black       G0.5        G1.5        black       G3.5
```

Illustrative sequence, assuming interpolation resumes immediately after the cut. R is a rendered endpoint. G is an intermediate between two consecutive endpoints. Only the bottom row reaches the audience. Black means no game image. No original menus, loading screens, HUD or debug overlays appear in the first experiment. Keep controls and diagnostics outside the viewer. A later streaming version can keep a separate player view if capture selects only the verified viewer.

The promise concerns **which frames are shown**. DLSS can reuse pixels, reconstruct a static image exactly or composite UI. No evidence here supports a claim that every pixel is newly invented. Super Resolution, Ray Reconstruction and DLAA alone produce no eligible midpoint. NVIDIA [distinguishes these features](https://developer.nvidia.com/rtx/dlss/get-started).

## Required DLSS options

Include **2×, 3×, 4×, 5× and 6×**. Each label uses the conventional DLSS multiplier. After excluding the rendered endpoint these yield up to **1, 2, 3, 4 and 5** intermediate images per pair respectively. Show unavailable options disabled with the actual capability or validation reason. See [mode selection and pacing](modes.md). Prove 2× first, then complete every supported multiplier before declaring the DLSS work done.

## Feasibility by target

| Target | Decision | Reason |
| --- | --- | --- |
| Small D3D12 renderer with source access | Build first | Direct NGX gives the application both output selection and a way to reject copies. |
| Game with engine source or a supported rendering plugin | Next | Must access pre-present color, depth, motion, camera history, scene resets and the final presentation path. See [game integration](integration.md#moving-into-a-game). |
| Game that already uses Streamline | Test separately | A matching flag exists. [Report #140](https://github.com/NVIDIA-RTX/Streamline/issues/140) says it was ignored on 2.14.16. No strict fallback guarantee found. |
| Arbitrary installed game, screen capture or recorded video | No verified universal path | A desktop image lacks the required game buffers and authoritative per-image interpolation status. Dropping alternate presents can expose real frames. |
| AMD FSR | Later | [AMD findings](fsr.md) cover the generated-only option and fallback cases. Treat interpolation and machine learning as separate claims for each version. |

## Start here, Claude

1. Read [DLSS evidence and tradeoffs](dlss.md), then [implementation contract](integration.md). Target Windows x64, D3D12, one SDR window, fixed 1080p, one interpolated frame per pair. Keep the SDK external. No framework or package manager has been selected.
2. Prove a black-only window and test the admission rules with synthetic inputs. Then render a moving object offscreen, integrate NGX and record the disable byte on the first frame, steady motion and forced resets. On unsupported hardware, finish the policy tests and report the GPU portion blocked. Never label a mock result as DLSS.
3. Run [the verification protocol](validation.md). Save the per-frame trace and a synchronized capture. A permanently black screen fails. A single real game frame also fails.
4. After passing at 2×, implement the full [mode matrix](modes.md) and integrate one source-accessible game scene. Test each supported multiplier and live changes. Keep the Streamline flag test optional. Leave UI compositing, recording features and FSR for later. No generic injector, launcher, backend, cross-vendor abstraction or replacement ML model is needed.

**First milestone deliverable** — reproducible local build instructions, pinned SDK and driver details, capability report, passing safety tests and a short capture that demonstrates motion, a forced cut and recovery. Follow the [release checks](dlss.md#before-distribution) before packaging software.
