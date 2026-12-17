# Glass backdrop prototype

Developed on `prototype/glass-backdrop`, based on `14426119`. Glass and combined native blur remain opt-in for daily testing; see the [effects guide](../user/effects.md#glass-backdrop-inputs-proposed-api) and [blur configuration](../user/appearance.md#blur).

## Choice

Reuse the native dual-Kawase pyramid and expose its half-resolution result alongside the raw live backdrop. The revised glass material needs one blurred texture read per fragment, with continuous frosting and a refractive bevel, tint and subtle highlights. Both sampling helpers remain available to other materials. The demo does not read time or history. There is no general render-pass graph.

The new per-preset `backdrop_input` settings, C setter and GLSL helpers are proposed API. Existing presets retain their single-pass behaviour. Native blur's scene cache is unsuitable here because it omits overlapping live windows; this prototype uses the existing live blur path and scratch pool. It bypasses native noise/colour controls, leaving material colour to the shader.

The alternative benchmark implements Studio's dense separable Gaussian, with radius 72 and sigma 24, and a half-resolution variant with radius 36 and sigma 12. The alternative is benchmark-only; it does not add an alternate production pipeline. A Gaussian has a more precisely defined response, but the native result is already smooth on the test boundaries, gradients and fine-line scene at considerably less cost. Half-resolution Gaussian also preserves smooth gradients and would be a reasonable future option if an exact Gaussian response becomes a requirement.

## Coordinates and rendering

The raw and blurred helpers map surface UV through the same inverse output transform. Their distinct texture matrices account for the half-resolution buffer and odd output dimensions. They accept UV beyond the window up to the configured displacement margin. Only the actual available scene boundary is clamped. The old helper keeps its existing surface-local contract.

Visibility retains the underlying scene in the sampling halo, including behind foreground occluders. Damage includes blur support plus declared displacement. Animation captures reserve that support without changing the material's logical size or its final clip. Capture origins align to the deepest native blur grid; otherwise entering an animation can shift the blur's sampling phase at fractional scales. The material joins the horizontal and vertical edge profiles into a smooth height field and derives the refraction direction from its analytic gradient, avoiding a diagonal nearest-edge crease at corners. The final result uses the existing blur mask, corners and transparency threshold before client content is drawn.

Blur textures and the material output use the renderer's existing scratch leases, working format, renderer recovery and failure path. The code retains existing capture exclusion, shader reload and history handling. The glass input does not introduce history or continuous-frame scheduling.

## Reproduction

Measurements, verification logs and synthetic comparison images are versioned here. Raw TTY archives and personal-wallpaper captures remain unversioned local artifacts at the paths recorded below. Run `tools/glass-benchmark --captures` from a logged-out TTY to generate fresh captures on your own desktop.

Run from the repository root with a DRM render node:

```sh
nix develop
meson compile -C build-debug -j 4 umbriel umbrielfx-glass-test
bash tests/glass/compare.sh /tmp/umbriel-glass-comparison
python3 tests/glass/report.py /tmp/umbriel-glass-comparison
```

The report script needs Pillow. The renderer runner itself has no new dependencies. PPM captures and CSV results are generated even without Pillow. `GLASS_TEST_BIN` can select a release build. `UMBRIELFX_TEST_DRM_DEVICE` selects a specific GPU.

All three material variants use the same window geometry, radius-10 compositor clip, 0.05 dark client alpha, opaque foreground strokes, output, scene and scale. The original fixture is an **unchanged copy** of the supplied `lysec-original.glsl` (80 randomized body samples plus 24 rim samples). Its internal radius-36 bevel and original tint/dither are preserved, so its material styling intentionally differs from the new preset. This is not a screenshot reproduction of Studio's whole browser UI. Reference source and MIT attribution are in `tests/fixtures/glass`; the demonstration shader carries the full MIT notice.

The main performance matrix uses a fixed 1920×1080 output, window sizes 640×400, 960×600 and 1440×900, and three patterns: flat boundaries, smooth gradient and thin bright lines. The scene is pre-rendered into one background texture so gradient complexity does not change scene traversal cost. Each case warms for 10 frames and measures 100 full scene submissions using hardware GPU timestamps and a completion fence; readback is outside the timing interval. These intervals include submission starvation/driver gaps and are **not exclusive shader-busy counters**. Medians and p95 are reported, with no subtraction of a baseline. Other desktop GPU work and clock changes can affect the results.

The Gaussian microbenchmark measures only two blur passes over the window plus a 72-pixel halo; it excludes glass shading, client compositing and the rest of the scene. Full and half variants use identical source regions. Their times must not be read as complete compositor frame times.

## Results

### Initial pipeline comparison

These measurements and captures retain the initial material, preserved in `tests/fixtures/glass/initial-prototype.glsl`. The current demonstration has the rounded-bevel revision described below. Measured on 2026-12-10: NVIDIA GeForce RTX 5060 Laptop GPU, OpenGL ES 3.2, NVIDIA 620.73.04, debug compositor build. Whole-frame GPU timestamp medians for the flat-boundary scene, in milliseconds:

| Window   | Native blur | Exact original | Glass prototype | Glass p95 |
| -------- | ----------: | -------------: | --------------: | --------: |
| 640×400  |       0.129 |          0.984 |           0.133 |     0.509 |
| 960×600  |       0.168 |          2.256 |           0.164 |     0.440 |
| 1440×900 |       0.211 |          5.544 |           0.233 |     0.439 |

The initial prototype removes the original's patterned sampling grain on the boundary and fine-line scenes. Foreground strokes remain sharp. The half-resolution blur retains smooth gradients. Its raw contribution at the rim preserves fine lines, but later visual feedback identified this clearer strip and the weak distortion as flattening the material; the revision below addresses these issues.

The separate Gaussian **blur-only** microbenchmark on those same window regions plus a 72-pixel halo measured:

| Window   | Full-resolution H/V | Half-resolution H/V | Full intermediate MiB | Half intermediate MiB |
| -------- | ------------------: | ------------------: | --------------------: | --------------------: |
| 640×400  |            0.646 ms |            0.116 ms |                  3.25 |                  0.81 |
| 960×600  |            1.442 ms |            0.256 ms |                  6.27 |                  1.57 |
| 1440×900 |            2.919 ms |            0.241 ms |                 12.62 |                  3.15 |

Half-resolution Gaussian differs from full resolution by mean absolute RGB code errors of 0.056, 0.035 and 0.192 out of 255 for the three 640×400 patterns; the maximum is 2 codes. This supports downsampling. Its blur alone approaches or exceeds the complete native-glass frame cost, so adding a compositor multipass API is not justified for this prototype. This comparison does not establish a universal GPU ranking; dense Gaussian could be optimized further with paired bilinear taps.

- [Original / native / glass contact sheet](glass-backdrop-results/comparison.png)
- [Full / half Gaussian contact sheet](glass-backdrop-results/gaussian-comparison.png)
- [Fractional 1.5× rotated output, shown upright](glass-backdrop-results/fractional-rotated.png)
- [Full frame measurements](glass-backdrop-results/frames.csv), [Gaussian measurements](glass-backdrop-results/gaussian.csv), [quality differences](glass-backdrop-results/quality.json)
- Full-size 1080p captures for all three patterns and methods are retained in `glass-backdrop-results/*-640-*.png`. The runner reproduces all larger captures too.

### Rounded bevel revision

The initial material mixed up to 18% raw backdrop into the outside edge while its displacement peaked at 4.95 logical pixels. This made high-contrast boundaries noticeably sharper at the rim without enough bending to convey thickness. The revised material keeps the same frosting across the bevel, using one blurred sample, and widens the optical transition from 28 to 44 logical pixels. A smoothly varying incidence angle and a stylized refraction profile (index 1.45, optical thickness 120) produce peak displacement of 25.96 pixels. This is an art-directed profile, not a physically calibrated glass model. Displacement returns smoothly to zero at the outer edge and body. Capture padding increases from 16 to 32 logical pixels; the clip radius remains 10.

A new diagonal boundary and broad bright stripe make the bend visible. Straight boundaries aligned with the sampling displacement cannot demonstrate that component of refraction. Before/after captures use identical scene, geometry, alpha and scale; **before is left, revised is right**:

- [Diagonal boundary and bright stripe](glass-backdrop-results/rounded-bevel/comparison-3.png)
- [Flat boundaries](glass-backdrop-results/rounded-bevel/comparison-0.png), [gradient](glass-backdrop-results/rounded-bevel/comparison-1.png), [thin lines](glass-backdrop-results/rounded-bevel/comparison-2.png)

Same GPU and timing method as above, measured consecutively for each pair:

| Window   | Initial median | Rounded median | Rounded p95 |
| -------- | -------------: | -------------: | ----------: |
| 640×400  |       0.124 ms |       0.125 ms |    0.243 ms |
| 960×600  |       0.150 ms |       0.148 ms |    0.240 ms |
| 1440×900 |       0.198 ms |       0.198 ms |    0.282 ms |

The differences are too small to establish a performance improvement. Both versions retain 10,886,400 bytes of scratch payload at 1920×1080, with no additional buffers or passes. Wider padding can increase the damaged/captured region; this full-frame benchmark does not quantify interactive partial-damage cost. The revised shader passes 48 movement/resize/halo/identity-capture cases (thin lines and diagonals, three scales, eight transforms), plus the Foot alpha/threshold/static-frame harness check. [Measurements](glass-backdrop-results/rounded-bevel/frames.csv), [verification log](glass-backdrop-results/rounded-bevel/verification.log), and [shader hashes](glass-backdrop-results/rounded-bevel/shader-sha256.txt) accompany the captures.

Reproduce with a DRM render node and ImageMagick available:

```sh
nix develop --command meson compile -C build-debug umbrielfx-glass-test
nix develop --command env GLASS_AFTER_SHADER=tests/fixtures/glass/rounded-prototype.glsl bash tests/glass/bevel.sh /tmp/umbriel-glass-bevel
```

The shader and preset reload through the existing config watcher; no compositor rebuild is required for this material revision. The TTY session config includes the updated preset automatically.

### Smooth corner revision

Live review of the stronger bevel exposed a diagonal crease where its nearest-edge refraction direction switched between the horizontal and vertical edges. The current material multiplies the two smooth edge profiles into a single optical height field and uses its analytic gradient for direction. This removes the narrow corner transition while preserving the straight-edge profile, peak displacement, frosting and radius-10 clip. It still uses one texture sample, the same padding, and the same buffers/passes.

[Corner close-up](glass-backdrop-results/smooth-corners/corner-closeup.png) and [full comparison](glass-backdrop-results/smooth-corners/comparison-3.png) show the previous rounded bevel on the left and smooth corners on the right. The 48 movement/resize/halo/capture cases and Foot transparency/static-frame check pass. Flat-boundary GPU medians at 640×400, 960×600 and 1440×900 are 0.125, 0.148 and 0.201 ms, versus 0.125, 0.148 and 0.197 ms before; scratch payload remains 10,886,400 bytes at 1920×1080. [Measurements](glass-backdrop-results/smooth-corners/frames.csv) and [verification log](glass-backdrop-results/smooth-corners/verification.log) are retained with the captures.

```sh
nix develop --command env GLASS_BEFORE_SHADER=tests/fixtures/glass/rounded-prototype.glsl GLASS_BEFORE_PADDING=32 bash tests/glass/bevel.sh /tmp/umbriel-glass-corners
```

### Attached title bar

The opt-in `backdrop_input.include_title_bar = true` demonstration now shades the translucent compositor title bar and client in one backdrop node. Its coordinates cover the full frame, so the seam has no refraction bevel or inner rounded corners. A faint one-logical-pixel line separates the controls from the client (10% white focused, 6% unfocused). This replaces the two separate backdrop passes previously used with a title bar; it adds no image buffers.

The client continues to supply its own alpha mask at its original position. The title-bar band contributes independently to the same stencil, allowing it to remain glass when the client is opaque or fully transparent without extending glass into a below-threshold client. Client-requested regions and shape clips stay confined to the client and are unioned with the title band. Popups retain their own backdrop. Opaque/hidden title bars, missing shaders and presets without the opt-in retain the existing path.

[Before/after attached title-bar capture](glass-backdrop-results/attached-titlebar/comparison.png) shows separate surfaces on the left and the shared frame on the right. Geometry, background and alpha are identical. Validation passed 226 config cases and ten focused compositor checks, including a new seam-coordinate/hairline/independent-alpha test at scales 1 and 1.25, plus reload, capture, overview, native title-bar blur and input regression checks. The test log is retained [here](glass-backdrop-results/attached-titlebar/validation.log). Reproduce the capture with:

```sh
nix develop --command env NIX_HARDENING_ENABLE= GLASS_FRAME_CAPTURES=/tmp/umbriel-glass-attached bash tests/harness/check.sh ./build-debug/umbriel effect/glass_frame -j1 -v
```

This part changes compositor code and requires restarting the prototype session; shader reload alone is insufficient. The TTY launcher's config already enables it through the demonstration preset.

## Physical TTY comparison, 10 December 2026

The isolated second run (`20261210-191148-290373`) completed all 160 phases with 24,629 timed frames, no failed measured commits, no missing timers, and zero frames in all 32 idle phases. The scene guard accepted only benchmark-owned clients; the log contains only the `glass-benchmark` application ID. The first physical run (`20261210-184947-287174`) remains invalid because Peepers was launched by `graphical-session.target`; its data is not used here.

This was a **debug, optimization-0 build** on the Intel ARL compositor renderer (Mesa 26.3.1), with a 1920×1080 eDP panel at 143.998 Hz. NVIDIA 620.73.04 initialized a secondary DRM renderer, not the measured Umbrielfx compositor renderer. The workloads requested 60 updates/second, using identical 640×400 logical-pixel clients, alpha 13/255, attached/separate title-bar modes as described in the benchmark documentation, one or four overlapping windows, scales 1 and 1.25, and two reversed-order repetitions. These figures must not be directly compared with earlier NVIDIA offscreen fixture timings.

The following values pool the timed frame samples from both repetitions and report **median scene completion milliseconds**, including CPU submission and GPU completion. They are not pure GPU execution times or a release-build performance guarantee.

| Scale | Windows | Workload | Native live | Native cached | Glass | Glass vs live |
| ----- | ------: | -------- | ----------: | ------------: | ----: | ------------: |
| 1     |       1 | move     |       2.168 |         1.251 | 1.970 |         -9.2% |
| 1     |       1 | resize   |       1.791 |         1.230 | 1.623 |         -9.4% |
| 1     |       1 | backdrop |       1.693 |         1.124 | 1.997 |        +17.9% |
| 1     |       4 | move     |       4.154 |         2.379 | 3.886 |         -6.4% |
| 1     |       4 | resize   |       4.113 |         2.400 | 3.804 |         -7.5% |
| 1     |       4 | backdrop |       2.967 |         1.586 | 4.319 |        +45.6% |
| 1.25  |       1 | move     |       2.516 |         1.517 | 2.380 |         -5.4% |
| 1.25  |       1 | resize   |       2.081 |         1.384 | 1.963 |         -5.7% |
| 1.25  |       1 | backdrop |       1.765 |         0.961 | 2.388 |        +35.3% |
| 1.25  |       4 | move     |       5.254 |         3.154 | 5.325 |         +1.4% |
| 1.25  |       4 | resize   |       5.144 |         3.057 | 5.222 |         +1.5% |
| 1.25  |       4 | backdrop |       3.112 |         1.628 | 5.596 |        +79.8% |

Glass was 6–9% faster than live blur for movement/resizing at scale 1. At scale 1.25 it was about 5–6% faster for one window and 1–2% slower for four. Changing the bottom-layer scene was 18–80% more expensive with glass. The small movement/resizing differences are descriptive observations from two short repetitions, not a statistically established improvement. Different modes also produced different frame counts in some workloads; this is a whole-compositor comparison, not a fixed count of identical GPU draws.

Cached native blur was cheaper, but is not visually equivalent: the blue square is a `BOTTOM` layer surface, while the cache is generated in the `BACKGROUND` layer. The cached captures therefore omit this square behind the windows, as well as excluding live overlapping window contents. Its backdrop-change workload does not measure rebuilding a changing wallpaper cache. The results compare glass against **live native blur** for equivalent scene coverage; cached blur remains a separate production-cost reference.

Tracked renderer scratch/cache payloads were stable across scales, window counts and repetitions:

| Mode          | Payload bytes |   MiB |
| ------------- | ------------: | ----: |
| Native cached |     2,073,600 |  1.98 |
| Native live   |    10,886,400 | 10.38 |
| Glass         |    19,180,800 | 18.29 |

Glass adds 8,294,400 bytes (7.91 MiB), exactly one 1920×1080 RGBA8 buffer, over this actual compositor's live-blur path. These measured totals include additional pooled intermediates absent from the earlier minimal renderer fixture described below. They are shared renderer buffers rather than per-window allocations, and exclude swapchains, non-pool composition storage, stencil, allocator padding and driver overhead. No new tracked allocations occurred inside any measured phase after warmup. CPU use was broadly similar to live blur and was not consistently lower with glass.

All 384 late driver ticks belonged to churn: each synchronous close/remap operation exceeded the 16.7 ms driver tick, including in the effects-off baseline. They are not 384 GPU deadline misses. Single-window glass churn also submitted more frames (36 versus 24 per phase), so churn medians mix different frame types and should not be interpreted as a simple speedup. A scale-change page flip was deferred and successfully retried between timed phases at 19\:17:28; there were no failed commits inside the measured intervals. The timed summaries do not cover that configuration transition.

Inspection of the retained glass captures shows smooth frosting, rounded corners and an attached title/client material, with no obvious patterned grain in this flat-boundary scene. Overlapping glass compounds its tint and appears darker than native blur. These stills do not establish absence of transient artifacts during movement or validate smooth-gradient/thin-line quality; those remain covered by the separate reference fixtures and earlier checks.

**Decision:** retain the native pyramid and the opt-in glass path. There is no general performance case for replacing native blur globally: changing live scenery and memory both cost more, and cached blur serves a different, cheaper use case. The next optimization candidate is the full-output material intermediate and the work done when backdrop damage changes; this run does not establish which subpass dominates.

The running prototype was not reconfigured or restarted during this analysis. Evidence and reproduction:

- Full raw run, configurations, logs, source snapshots and all captures (local artifact: `glass-backdrop-results/tty-20261210-191148/raw-run.tar.gz`).
- [Per-phase summary CSV](glass-backdrop-results/tty-20261210-191148/summary.csv) and [pooled median/p95 comparison JSON](glass-backdrop-results/tty-20261210-191148/paired-comparison.json).
- One glass window at scale 1 (local artifact: `glass-backdrop-results/tty-20261210-191148/glass-1.0-1.png`).
- Four windows at scale 1.25: glass (local artifact: `glass-backdrop-results/tty-20261210-191148/glass-1.25-4.png`), live native blur (local artifact: `glass-backdrop-results/tty-20261210-191148/native_live-1.25-4.png`), cached native blur (local artifact: `glass-backdrop-results/tty-20261210-191148/native_cached-1.25-4.png`).
- [TTY launcher and measurement methodology](../../tools/glass-benchmark.md). The launcher now defaults to the realistic release-build workload below; this older run used the synthetic profile and a debug build.

## Realistic optimized TTY comparison, 10 December 2026

Run `20261210-204542-305633` completed all 64 phases with 13,965 timed frames, no missing timers, no failed measured commits, and no foreign clients. All 16 idle phases submitted zero frames. This uses the separate **release, optimization-3 build**, with LTO disabled and harness IPC enabled, on the same Intel ARL renderer and 1920×1080 143.998 Hz panel. The running interactive prototype was not restarted or modified during analysis.

The scene uses the user's detailed wallpaper (`wallhaven-9oe8yd.jpg`), snapshotted and hashed in the evidence archive, in the BACKGROUND layer at physical output resolution with cover fitting. Idle, movement and resizing contain exactly one foreground window. Scrolling contains exactly two windows: one foreground window over one opaque document. Every scrolling phase acknowledged all 180 requested updates. Foreground size is 640×400 logical pixels, alpha 13/255; scales are 1 and 1.25. Each case has a one-second warmup and two three-second measurements in reversed mode order, requesting 60 workload updates per second. These are short controlled workloads, not a full desktop endurance test.

Values pool the actual timed frames from both repetitions. **Scene completion milliseconds include CPU submission and GPU completion; they are not pure GPU busy time or complete presentation latency.** Parentheses contain p95. A negative percentage means lower median completion time with glass.

| Scale | Workload      | Native live, ms |     Glass, ms | Glass vs live |
| ----- | ------------- | --------------: | ------------: | ------------: |
| 1     | move          |   2.197 (2.280) | 2.060 (2.149) |         -6.2% |
| 1     | resize        |   1.899 (2.105) | 1.782 (1.961) |         -6.1% |
| 1     | scroll behind |   1.839 (2.179) | 1.851 (2.075) |         +0.6% |
| 1.25  | move          |   2.592 (2.668) | 2.519 (2.620) |         -2.8% |
| 1.25  | resize        |   2.259 (2.408) | 2.221 (2.398) |         -1.7% |
| 1.25  | scroll behind |   2.341 (2.587) | 2.204 (2.550) |         -5.9% |

Glass is approximately at parity with live blur in this realistic workload, with modestly lower measured medians in five of six cases. The earlier 18–80% changing-backdrop penalty did not recur. This does **not** isolate wallpaper complexity: build optimization, backdrop source, damage geometry and window counts also changed. Two short repetitions do not establish a statistically reliable speedup. Movement produced 298 frames per mode across repetitions, scrolling 720, and resizing 719–754; the resize comparison includes different frame mixes. The requested 60 Hz driver rate is not a claim of 60 distinct presentations per second.

The native cached medians range from 1.113 to 1.587 ms, but its scrolling captures omit the opaque document behind the foreground window. Both glass and live blur correctly include that document. Cached blur now includes the actual wallpaper and remains a useful cheaper choice when only that background should be blurred; it is not equivalent to live scene sampling.

Memory matches the previous physical run: native live **10.38 MiB**, glass **18.29 MiB**, native cached **1.98 MiB** of tracked scratch/cache payload. Glass adds **7.91 MiB**, one full-output RGBA8 buffer, shared between windows. No tracked allocations occurred during measured phases. These totals exclude swapchains, non-pool storage, padding and driver overhead.

The single late driver tick occurred in effects-off resizing. Pending page flips at startup and the scale transition were deferred before the relevant timed phases; no measured commit failed. The captures show smooth frosting and a rounded refractive rim without obvious patterned grain, with consistent foreground geometry between modes. The material remains visibly different from native blur, including tint and refraction. Stills cannot establish absence of transient movement artifacts.

**Updated decision:** the measured cost supports using the opt-in glass material for ordinary single-window and one-over-another use on this machine. There is no evidence here for an 18–80% everyday penalty versus live blur, nor enough evidence to replace all blur modes for performance alone. Keep the native blur pyramid underneath glass, retain cached blur for its cheaper background-only use case, and treat the extra full-output buffer as the main measured tradeoff.

Evidence and reproduction:

- Raw metrics, logs, configurations, build/source snapshots and normalized wallpaper (local artifact: `glass-backdrop-results/tty-20261210-204542/raw-run.tar.gz`). Full capture set also remains in the original local run directory.
- [Per-phase summary CSV](glass-backdrop-results/tty-20261210-204542/summary.csv) and [pooled medians/p95 JSON](glass-backdrop-results/tty-20261210-204542/paired-comparison.json).
- Single glass window over wallpaper at scale 1.25 (local artifact: `glass-backdrop-results/tty-20261210-204542/glass-1.25-1.png`).
- One window over a scrolling document at scale 1.25: glass (local artifact: `glass-backdrop-results/tty-20261210-204542/glass-1.25-1-scroll.png`), live native blur (local artifact: `glass-backdrop-results/tty-20261210-204542/native_live-1.25-1-scroll.png`), cached native blur (local artifact: `glass-backdrop-results/tty-20261210-204542/native_cached-1.25-1-scroll.png`).
- From a logged-out TTY: `./tools/glass-benchmark --modes off,native_live,native_cached,glass --captures`. See [methodology and build instructions](../../tools/glass-benchmark.md); use `--wallpaper PATH` with the archived wallpaper for the same source pixels.

### Follow-up: isolate the rendering path from glass styling

The benchmark now also provides `frosting`, which uses the full glass path and identical blur inputs, padding, masks and attached title bar, but returns only `umbriel_sample_blurred(uv)`. Comparing it with native blur and full glass distinguishes path differences from refraction/tint/highlight cost. Kernel parameters match; the final native upsample and the material's bilinear sample still differ, so captures must establish acceptable quality before treating frosting as a replacement.

`--stage-timings` adds bounded, asynchronous timestamps for the blur pyramid, material draw, final masked composite and enclosing backdrop invocation, plus per-stage call counts. It reuses the existing timer lifetime and cleanup. Native blur's fused final upsample belongs to the composite interval. These GPU timeline intervals include submission gaps; the enclosing interval overlaps the others. Queries are absent by default and add overhead when enabled. Run the comparison once without them for total cost, then once with them for attribution; [commands and interpretation](../../tools/glass-benchmark.md) are documented.

The NVIDIA headless validation exposed an availability-query entry point that did not provide usable results. The shared timer and Tracy collector now use initialized unsigned availability values and the core query function on GLES 3. After this correction, all 40 profiled smoke phases completed with 501 timed frames, no missing completion/stage samples, and zero idle frames. Moving native-blur windows recorded two backdrop/pyramid calls per frame; frosting and glass recorded one each. This verifies the instrumentation and identifies a path difference; these headless runs alongside the desktop are not performance evidence. The physical comparison follows.

### Physical frosting/path comparison, 10 December 2026

Both physical runs completed the full five-mode matrix, including off and cached controls: `20261210-211955-321780` without stage queries (80 phases, 17,472 timed frames) and `20261210-212641-322050` with them (80 phases, 17,476 timed frames). All phases are valid, all 40 combined idle phases submitted zero frames, no measured commits failed, and no completion or requested stage samples were missing. There were no foreign-client markers or warm-phase allocations. Each scrolling phase acknowledged all 180 updates and contained exactly two windows; other phases contained one. Two late driver ticks per run occurred only in off/cached resize controls. Startup/scale-change page flips were deferred outside the measured intervals.

Both runs use the same binary, shader, client and benchmark-driver hashes, release O3 without LTO, Intel ARL/Mesa renderer, 1920×1080 143.998 Hz panel, 640×400 logical foreground size, alpha 13/255, and the same wallpaper source. Decoded wallpaper pixels also match exactly; normalized PNG file hashes differ because of encoding metadata. The captured document was reset outside measurement, and exposed document pixels match across the three relevant modes at both scales.

Whole-scene completion medians from the **run without stage queries**, pooling both three-second repetitions, in milliseconds:

| Scale | Workload      | Native live | Frosting only | Full glass | Frosting vs native |
| ----- | ------------- | ----------: | ------------: | ---------: | -----------------: |
| 1     | move          |       2.194 |         1.992 |      2.057 |              -9.2% |
| 1     | resize        |       1.922 |         1.724 |      1.777 |             -10.3% |
| 1     | scroll behind |       1.923 |         1.774 |      1.843 |              -7.8% |
| 1.25  | move          |       2.593 |         2.395 |      2.514 |              -7.6% |
| 1.25  | resize        |       2.246 |         2.136 |      2.225 |              -4.9% |
| 1.25  | scroll behind |       2.323 |         2.148 |      2.257 |              -7.5% |

These are CPU-submission-plus-GPU-completion times, not pure GPU busy time. Frosting was faster in both individual repetitions of all six cases, with lower pooled p95s too. Removing optical styling saved about 0.05–0.12 ms compared with full glass. This is consistent evidence for investigating the path, but two short repetitions on one GPU/window size do not establish a universal speedup or the exact benefit of any single code change.

The stage-instrumented run confirms two backdrop and pyramid calls per moving native-blur frame versus one for frosting/glass, at both scales. The native title bar and body use separate paths; the material combines them. For scrolling at scale 1.25, pooled stage medians were:

| GPU timeline interval | Native live, ms | Frosting, ms | Glass, ms |
| --------------------- | --------------: | -----------: | --------: |
| Enclosing backdrop    |           0.838 |        0.761 |     0.882 |
| Blur pyramid          |           0.363 |        0.330 |     0.331 |
| Material shader       |           0.000 |        0.087 |     0.209 |
| Mask/final composite  |           0.470 |        0.336 |     0.336 |

The enclosing interval overlaps the other intervals; medians are independently pooled and need not add up. Native's final upsample is fused into its composite, while frosting/glass sample the half-resolution result in the material stage. Full glass adds roughly 0.08 ms of material time at scale 1 and 0.12 ms at scale 1.25 over frosting, with similar pyramid/composite costs.

**Call count is not the whole explanation.** During movement, frosting's pyramid interval is actually longer than native's (0.387 vs 0.292 ms at scale 1; 0.482 vs 0.370 ms at scale 1.25), and its enclosing backdrop interval is slightly longer too. Resizing/scrolling show lower frosting pyramid costs. Overall completion also includes other scene work, CPU submission and scheduling; the stage timings do not prove title-bar sharing alone caused the total saving. Different final filtering, sampling padding, damage regions and frame mixes remain relevant. Use the unprofiled run for total costs, not subtraction across separately profiled runs.

The frosting captures show smooth blur without the glass tint or refractive rim. Native and frosting are visually close in these scenes, but their final filters are not pixel-identical; broader equivalent-quality validation remains necessary before a general replacement. Both frosting and glass retain **18.29 MiB** of tracked buffers versus native live's **10.38 MiB**, an extra **7.91 MiB** shared full-output RGBA8 intermediate. Removing shading alone does not remove that allocation. Cached blur remains the cheaper background-only alternative and does not include the document.

**Recommendation:** investigate a combined title-bar/body operation for ordinary live blur while retaining its fused final composite, then repeat the same quality/cost comparison. That could transfer useful path savings without requiring the glass material intermediate. Keep this an experimental change until equivalent quality, native blur controls, masks, damage and memory behavior are verified. The results do not justify replacing the blur kernel or globally selecting frosting as-is. The running prototype was unchanged during analysis.

Evidence:

- Both raw runs: metrics, logs, configs, build/source snapshots and wallpaper (local artifact: `glass-backdrop-results/tty-paths-20261210/raw-runs.tar.gz`).
- Total-cost [phase CSV](glass-backdrop-results/tty-paths-20261210/total-summary.csv) and [pooled comparison JSON](glass-backdrop-results/tty-paths-20261210/total-path-comparison.json).
- Stage [phase CSV](glass-backdrop-results/tty-paths-20261210/stages-summary.csv) and [pooled comparison JSON](glass-backdrop-results/tty-paths-20261210/stages-path-comparison.json).
- Scale-1.25 scrolling-document captures: native live (local artifact: `glass-backdrop-results/tty-paths-20261210/native_live-1.25-1-scroll.png`), frosting (local artifact: `glass-backdrop-results/tty-paths-20261210/frosting-1.25-1-scroll.png`), glass (local artifact: `glass-backdrop-results/tty-paths-20261210/glass-1.25-1-scroll.png`). Wallpaper-only versions are retained alongside them; full capture sets remain in the original local run.
- [Verification metadata](glass-backdrop-results/tty-paths-20261210/verification.json). Reproduce the full matrix with `./tools/glass-benchmark --captures`, then `./tools/glass-benchmark --stage-timings`, from a logged-out TTY.

### Combined native blur prototype

Proposed `[appearance.blur] include_title_bar = true` now reuses the existing shared-frame geometry and independent title-band mask for native live blur. The default is false. An eligible rule-enabled window has one blur node spanning its client and translucent SSD title bar; the SSD's separate live node is suppressed. It still uses the native pyramid, colour/noise controls and fused final upsample/composite. There is no backdrop shader, material intermediate or new rendering API. Glass retains its separator; combining native blur does not add one.

The experiment leaves cached blur and active client-requested regions on their existing paths, including empty requests. Opaque or below-threshold title bars and windows without SSD retain existing behavior. Client-request fallback avoids combining regions/fades with different policies. Closing snapshots still use the existing title-only blur policy: they copy client buffers, not the live shared node. SSD live and snapshot blur configuration now share a helper. The initial snapshot regression was caught and fixed by the existing close-fade/slide assertions before validation completed.

Validation on the separate optimized benchmark build:

- 227 config-load cases, 50 config-change cases and 13 benchmark Python tests pass. The new key participates in scene/chrome reload and is off by default.
- Nine rendering harness checks pass: combined and existing native title bars, combined and existing refocus, combined and existing fused composites, glass attached frame, and the split ordinary/flipped damage matrices. Coverage includes independent client/title visibility, threshold and cached fallback, blur colour controls, overview, dragging, fade/slide closing snapshots, fractional scaling, and incremental-vs-full repaint after movement, resize and backdrop change across all eight transforms. Partial/empty client-request regions produce the same captures with the option on/off. The fused native composite continues to match the stored reference within one RGB code.
- Headless smoke run `20261210-214905-337640` passes all 48 phases, with 596 timed frames, no missing completion/stage samples, no failed measured commits, and zero idle frames. Moving `native_live` windows record two backdrop/pyramid calls per frame; `native_combined` records one each and no material call, at both scales.
- At the smoke test's 1280×720 output, both native modes retain 4,838,400 bytes of scratch/cache payload; frosting/glass retain 8,524,800. The combined path therefore avoids the material's full-output buffer in this validation. These are not total VRAM counts.
- The central client area is pixel-identical to separate native blur in all four inspected wallpaper/scroll captures at scales 1 and 1.25. Title-bar/corner-edge pixels are not identical (whole-capture maxima 31–57 RGB codes); the changed path must remain opt-in pending visual review. The shared frame changes separate-pass/edge behavior while retaining the kernel and final filter. Do not claim full-image pixel equivalence from the matching body region.

These headless checks are functional evidence, not a physical performance verdict. The running interactive session and its configuration were not changed. From a logged-out TTY, compare the new path in the same conditions:

```sh
./tools/glass-benchmark --modes native_live,native_combined,frosting,glass --captures
./tools/glass-benchmark --modes native_live,native_combined,frosting,glass --stage-timings
```

Each run has 64 phases and takes about five minutes. Retain the first for total cost, the second for stage attribution. Evidence: [harness checks](glass-backdrop-results/native-combined-validation/checks.log), [unit tests](glass-backdrop-results/native-combined-validation/unit.log), [smoke summary](glass-backdrop-results/native-combined-validation/smoke-summary.csv), [verification and pixel regions](glass-backdrop-results/native-combined-validation/verification.json), and scale-1.25 scrolling captures for separate native (local artifact: `glass-backdrop-results/native-combined-validation/native-live.png`) / combined native (local artifact: `glass-backdrop-results/native-combined-validation/native-combined.png`).

### Physical combined-native comparison, 10 December 2026

The new path completed its physical TTY comparison: `20261210-215607-339897` without stage queries (64 phases, 13,934 timed frames) and `20261210-220158-340148` with stage queries (64 phases, 13,922 timed frames). Both runs completed successfully with every phase valid, no foreign-client markers, no failed measured commits, no missing completion or requested stage timings, no tracked allocations during measurement, and zero frames in all 32 combined idle phases. Each scene contained one foreground window, with exactly one opaque document added for scrolling.

Both runs use identical binary, shader, driver and client hashes, release O3 without LTO, the Intel ARL/Mesa compositor renderer, the 1920×1080 143.998 Hz panel and matching decoded wallpaper pixels. Window size is 640×400 logical, alpha 13/255, with scales 1 and 1.25 and two three-second repetitions per case. The unprofiled glass scrolling phase at scale 1 had one late tick and 178 acknowledgements; all native/combined scrolling phases had 180. The profiled run had two late ticks in native-live resizing. Pending startup/scale-change flips were deferred outside timed phases.

**Total-cost run, without stage queries.** Values pool both repetitions and are median scene completion milliseconds (CPU submission plus GPU completion), not pure GPU busy time:

| Scale | Workload      | Native live | Native combined | Frosting | Glass | Combined vs native |
| ----- | ------------- | ----------: | --------------: | -------: | ----: | -----------------: |
| 1     | move          |       2.192 |           2.002 |    1.987 | 2.078 |              -8.6% |
| 1     | resize        |       2.016 |           1.753 |    1.710 | 1.824 |             -13.0% |
| 1     | scroll behind |       1.954 |           1.771 |    1.735 | 1.834 |              -9.4% |
| 1.25  | move          |       2.614 |           2.392 |    2.430 | 2.543 |              -8.5% |
| 1.25  | resize        |       2.274 |           2.057 |    2.086 | 2.266 |              -9.6% |
| 1.25  | scroll behind |       2.367 |           2.140 |    2.131 | 2.255 |              -9.6% |

Combined native blur is faster in both individual repetitions of all six comparisons, and its pooled p95 is lower in each. The observed saving is approximately 0.18–0.26 ms, or 9–13% after rounding. It is close to frosting's total cost while avoiding the material intermediate. Resizing can produce different frame mixes (716 native versus 733 combined frames at scale 1); these are whole-compositor workload comparisons. Two short repetitions on one machine/window size are not a universal performance guarantee.

**Stage attribution.** The profiled run confirms two native backdrop/pyramid calls per moving frame versus one combined call, with no material draw in either native mode. Both pyramid and final masked-composite intervals decrease in every tested combined case. At scale 1.25 with a scrolling document:

| GPU timeline interval | Native live, ms | Combined native, ms |
| --------------------- | --------------: | ------------------: |
| Enclosing backdrop    |           0.839 |               0.667 |
| Blur pyramid          |           0.364 |               0.254 |
| Mask/final composite  |           0.470 |               0.410 |

The enclosing backdrop interval falls about 20–23% across the six cases. It contains the other intervals; independently pooled medians must not be added as if exclusive. These timestamps include submission gaps and profiling overhead. The consistently reduced stages, together with one operation instead of two and unchanged native filtering, support the intended mechanism more directly than the earlier glass-path comparison.

**Memory and quality.** Both native modes retain exactly **10,886,400 bytes (10.38 MiB)** of tracked scratch/cache payload. Frosting and glass retain **19,180,800 bytes (18.29 MiB)**. Combined native therefore achieves the observed reduction without the extra **7.91 MiB** material buffer. This excludes swapchains, other composition storage, padding and driver overhead.

The central client body is pixel-identical between native modes in the wallpaper and scrolling captures at both scales. The retained comparison regions are recorded in the verification JSON. Whole images are not identical: title-bar/corner behavior differs, with maximum RGB-code deltas of 14/52 at scale 1 (wallpaper/scroll) and 56/53 at scale 1.25. Visual inspection shows smooth frosting and a rounded attached frame; the title/corner changes still warrant user review before making this a default. Stills do not establish absence of transient artifacts, although the earlier damage/lifecycle harness matrix passes.

**Decision:** retain the opt-in combined-native path as a promising native-blur optimization. It shows a consistent benefit in this representative one-window/one-over-another test with native memory use and no blur-kernel replacement. Keep full glass for its optical styling. No default or running-session configuration was changed during analysis; broader workload/hardware coverage and title-bar/corner acceptance remain prerequisites to a global default change.

Evidence:

- Both raw runs: metrics, configs, logs, build/source snapshots and wallpaper (local artifact: `glass-backdrop-results/tty-combined-20261210/raw-runs.tar.gz`).
- Unprofiled [phase CSV](glass-backdrop-results/tty-combined-20261210/total-summary.csv) and [pooled median/p95 JSON](glass-backdrop-results/tty-combined-20261210/total-path-comparison.json).
- Profiled [phase CSV](glass-backdrop-results/tty-combined-20261210/stages-summary.csv) and [pooled stage comparison JSON](glass-backdrop-results/tty-combined-20261210/stages-path-comparison.json).
- Scale-1.25 document captures: native live (local artifact: `glass-backdrop-results/tty-combined-20261210/native_live-1.25-1-scroll.png`) and native combined (local artifact: `glass-backdrop-results/tty-combined-20261210/native_combined-1.25-1-scroll.png`). Wallpaper-only counterparts are retained alongside them; all original captures remain in the local run.
- [Verification metadata](glass-backdrop-results/tty-combined-20261210/verification.json). Reproduce with the two four-mode TTY commands above.

## Memory

In the minimal renderer fixture, the native input retains a half-resolution scratch buffer plus a quarter-resolution scratch buffer. The glass material also retains a full render-target-size result buffer, as the existing backdrop implementation does. No additional full-resolution raw copy is needed at rest. The buffers are pooled per output and reused between windows, not permanently allocated per window.

For an RGBA8 output of W×H, the payloads are:

- Native blur: `4 × (ceil(W/2) × ceil(H/2) + ceil(W/4) × ceil(H/4))` bytes.
- Existing raw backdrop effect: `4 × W × H` bytes.
- Glass: the sum of those two amounts. At 1920×1080 this is 10,886,400 bytes (10.38 MiB), versus 2.47 MiB for native blur and 7.91 MiB for the raw effect.

These are tracked buffer payloads, excluding output swapchains, the scene texture, allocator stride/alignment and driver overhead. FP16 working targets double these payloads. Animations additionally retain their normal captures, a composed raw-backdrop scratch buffer, and possibly additional sizes in the scratch pool until its existing idle eviction policy retires them. This is the main remaining memory tradeoff: a window-sized material result could reduce resting memory further, but would require changing the existing backdrop composite path.

Dense Gaussian needs two intermediate RGBA8 buffers at its chosen resolution. At half resolution its intermediate payload is one quarter of full resolution. These standalone counts exclude the material result and raw source that a compositor integration would also need.

## Validation scope and limitations

Build and configuration tests passed. The six focused harness cases passed: existing backdrop, new input lifecycle, Foot-like low alpha, shader reload, window capture, and native blur composite. The rebuilt broader suite passed 186 of 187 tests. The remaining `hdr-sdr-capture` test cannot allocate an XR30 GBM target on this NVIDIA configuration; it fails before rendering. The identical failure was reproduced by building and running the untouched `14426119` baseline in `/tmp`; see [baseline evidence](glass-backdrop-results/baseline-hdr-failure.log). This is not evidence of a glass HDR failure or of full HDR validation.

The runner checks incremental frames against forced full repaints after movement, resizing and changes confined to the outside sampling halo. It also compares glass with and without an identity ancestor animation capture. The matrix covers odd window/output dimensions, scales 1, 1.25 and 1.5, and all eight output transforms. Incremental comparisons permit one 8-bit code of rounding; identity captures permit two. The lifecycle harness exercises the new input while retaining the established backdrop assertions for reload, fallback, capture exclusion, foreground preservation, title bars, popup inheritance, overview and static-frame gating.

The native kernel is not an exact Gaussian; this prototype does not aim at pixel identity with Studio. Its blur width scales with output scale but keeps an integer pyramid depth. The revised demonstration uses the same blurred input through the body and optical rim. Extremely large displacement must be declared in padding. Output edges clamp because pixels beyond that output are unavailable. Multi-output seam sampling and a live user-session visual review remain outside these isolated output tests.

## Bounded material chains (2026-12-15)

Glass, window effects and border-linked overlays now use one bounded material runner below client/title foreground. Native blur remains a shared input. Presets can supply one to eight ordered shader passes, with single-pass configuration retained. See [the material-chain evaluation](material-passes.md) for configuration, validation, measurements and remaining limits. This extends the prototype without introducing a general render graph.
