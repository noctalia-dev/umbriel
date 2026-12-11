# Glass versus native blur: TTY stress and performance comparison

The interactive prototype still uses `tools/glass-session` and inherits the production configuration. The benchmark launches the compositor directly on DRM/libinput from a TTY, with a private runtime directory and no connection to the host user-session bus. It does not start `graphical-session.target`, `umbriel-session.target`, or their services (including Peepers). Its dedicated configuration disables compositor autostarts, animations, borders and shadows, and enables one output. Production configuration files and service definitions are untouched.

Build from the repository root:

```sh
nix develop --command meson setup build-benchmark --buildtype=release -Db_lto=false -Dcpp_std=c++23 -Dtests=enabled -Dharness=enabled
nix develop --command meson compile -C build-benchmark -j 4 umbriel layer-client unmap-client
```

Log out of the graphical session, log into a local TTY (for example Ctrl+Alt+F3), then run:

```sh
cd /home/barrulus/dev/bumbriel
./tools/glass-benchmark --captures
```

The default **realistic** matrix takes approximately seven minutes: six modes, **one foreground glass window**, scales 1/1.25, idle/move/resize/scroll workloads, and two repetitions (96 phases). Each phase measures three seconds after warmup. Scrolling adds exactly one opaque document window behind the foreground window; other cases contain only the foreground window and wallpaper. There is no four-window stacking in the default run. It exits the compositor automatically and prints the report back on the TTY. Results go into a new timestamped directory under `build-debug/glass-benchmark/`.

For the focused separate-native / combined-native / frosting-only / full-glass investigation, run these consecutively from the same logged-out TTY (about five minutes each):

```sh
./tools/glass-benchmark --modes native_live,native_combined,frosting,glass --captures
./tools/glass-benchmark --modes native_live,native_combined,frosting,glass --stage-timings
```

The first run measures total cost with the usual completion timer. The second adds per-stage GPU timestamp queries to identify where work differs. Those queries can perturb scheduling and submission cost, so use the first run for the end-to-end verdict and the second for attribution. Both retain the same workload, build, geometry and blur parameters; each has 64 phases. `--modes` can select any distinct subset of the modes below. A single run with both `--captures --stage-timings` is also supported when only the instrumented comparison is wanted.

For a shorter physical check, an explicit wallpaper, or an optional synthetic stress run:

```sh
./tools/glass-benchmark --counts 1 --scales 1 --seconds 2 --repeats 1
./tools/glass-benchmark --wallpaper /path/to/wallpaper.jpg --captures
./tools/glass-benchmark --profile synthetic --counts 1,4,12 --seconds 10 --repeats 3 --hz 144 --captures
```

The realistic profile uses the current static cover image in Papers (`~/.local/state/papers/state.json`), or `--wallpaper PATH`. It snapshots the image as an sRGB PNG before launch and records source/snapshot hashes. The existing layer client paints it on the **BACKGROUND layer**, using a physical-output-resolution buffer and a viewporter destination for fractional scaling. This lets native cached blur include the same wallpaper. Image decode and fitting occur outside timed phases; a static wallpaper does not continuously repaint. The current Papers output is selected automatically unless explicitly overridden.

The benchmark defaults to `build-benchmark`, built with release `-O3` optimization and optional LTO disabled. Harness IPC remains enabled for deterministic settling. `--build-dir PATH` selects another build; the realistic profile rejects optimization-0 builds. The installed compositor and the running `build-debug` prototype are not replaced. The earlier flat-colour benchmark can still be reproduced using `--profile synthetic --build-dir build-debug --counts 1,4`.

Use `--output DP-1` to select an enabled output; otherwise the Papers output is used for the realistic profile, or the focused enabled output for the synthetic profile. `--size 960x600` sets client dimensions in logical pixels. Every mode uses exactly that geometry and alpha (13/255, approximately 0.05), title-bar height 40, matching title-bar alpha, radius 10, blur radius 5/passes 3, and neutral native blur colour adjustments. Geometry that does not fit at a requested scale fails instead of silently shrinking. For a larger window, reduce the scale or use a larger output.

`--hz` is the requested workload update rate, not a claim about achieved FPS. Match the monitor refresh rate when testing presentation cadence. Movement moves the foreground window over the fixed wallpaper; resizing changes that window. Scrolling advances a fixed opaque document four logical pixels per acknowledged update behind it. The document contains actual rasterized text, gradients and coloured blocks, pre-rendered once to avoid unrelated layout/network activity. It is a deterministic client workload, not a full browser benchmark. The synthetic profile additionally retains the old changing-square and churn workloads. The clients use the existing Wayland harness implementations. The foreground clients paint uniform translucent surfaces rather than text; the background scrolling document is opaque and never receives glass or blur rules. Idle phases send no scene changes and should produce zero frames. A passive IPC subscription watches windows and layer surfaces; snapshots also check phase boundaries. Any client whose PID is not owned by the benchmark aborts the run and writes `contamination.json`. This catches unexpected monitors, panels and apps without killing those applications individually or silently excluding their windows from the measurements.

## Modes and interpretation

| Mode              | Rendering                                                                                                                        |
| ----------------- | -------------------------------------------------------------------------------------------------------------------------------- |
| `off`             | Transparent clients, no glass or native blur: compositor baseline.                                                               |
| `native_live`     | Native blur sampling the live scene, including overlapping windows.                                                              |
| `native_combined` | Opt-in native live blur with one shared title/client operation and the existing fused final composite; no material intermediate. |
| `native_cached`   | Native optimized background cache. Overlapping windows are not part of that cached backdrop.                                     |
| `frosting`        | The glass path with an unchanged-coordinate blurred sample only: no refraction, tint or highlights.                              |
| `glass`           | Padded native dual-Kawase blur followed by the glass shader, with one attached title/client material.                            |

Glass replaces the selected native backdrop path, but **still uses the native blur algorithm**. This benchmark tests whether its complete rendering path is competitive; it does not assume glass eliminates blur work. Cached native blur includes the static wallpaper in the realistic profile. During scrolling it deliberately omits the live document window, so that case is not visually equivalent to live glass. In the synthetic profile it also omits the old BOTTOM-layer square. The `native_live` and `native_cached` title bar and client retain their existing separate rendering paths; `native_combined` enables proposed `[appearance.blur] include_title_bar = true`. This is an end-to-end comparison of actual compositor modes.

`native_combined` retains native radius/passes, colour/noise controls, masks, clipping and buffer pools. It uses the same final upsample as `native_live` and adds no glass shader or separator. Cached blur and active client requests keep their existing paths. Close snapshots preserve the existing native title-bar blur through the shared SSD configuration helper. This option is off by default outside the explicit benchmark mode.

Frosting and glass use identical input settings (radius 5, three passes, padding 32, attached title bar), masks, intermediate buffers and compositing. The only configuration difference is the shader source. Keeping the same padding deliberately avoids crediting frosting with reduced sampling support. Both shaders preserve premultiplied alpha. Native blur uses the same kernel parameters, but its final upsample/composite differs from the glass path's bilinear sampling of the half-resolution result; matched parameters do not guarantee pixel-identical blur width. Inspect the captures before attributing a speed difference to an equivalent-quality replacement. This experiment can identify reusable rendering-path savings; it does not introduce a new blur algorithm.

Mode order reverses on alternate repetitions. Warmup moves a window for at least ten frames to populate/reuse buffers and retire allocations from the preceding mode. Window geometry, output state and the number of submitted/late workload ticks are saved per phase. Optional PNG captures occur outside measured intervals for the idle wallpaper scene and the scrolling-document scene (the latter has a `-scroll.png` suffix). The document resets to offset zero and settles before its capture, so different timed tick counts cannot change the source pixels used for visual comparison. `scroll_acknowledgements` and the last acknowledged timed offset are recorded; a scrolling phase with no completed updates is invalid. Compare repeated runs on the same power profile, refresh rate and output; do not compare an instrumented debug build with an uninstrumented production build.

## Measurements and artifacts

`summary.csv` / `summary.json` contain each phase separately:

- Median/p95/p99 CPU build and commit-submission durations.
- Median/p95/p99 asynchronous scene render-completion duration. This **includes CPU submission plus GPU completion**, not pure GPU busy time. It reuses `wlr_scene_timer`, does not call `glFinish`, and leaves unsupported/disjoint/unavailable samples missing. Check `missing_timers` and `timing_available` before interpreting it.
- Compositor process CPU percentage (one fully occupied core = 100%), resident memory, rendered frames, failed commits and presentation interval p95.
- Renderer scratch/cache payload bytes and allocation counts, using the existing shared counters. These exclude swapchains, composition buffers outside those pools, stencil storage, allocator padding and driver overhead; they are not total VRAM usage. Idle memory uses the last pre-phase observation.
- Driver `late_ticks`, which detects a workload that could not sustain the requested rate. Presentation gaps are reported as intervals, not automatically labelled missed vblanks: idle, low-rate workloads and churn intentionally skip refreshes.

With `--stage-timings`, the same existing render timer also owns bounded timestamp pairs, collected asynchronously with no completion wait. The extra queries and their storage are absent when the option is disabled. They are destroyed with the timer, including failure/recovery cleanup. A maximum of 128 intervals per frame bounds profiling storage; exceeding it marks the entire stage sample missing instead of silently reporting a partial total. Unsupported, disjoint, unfinished and unavailable results are also missing (`stage_valid=0`, durations/calls `-1` in raw CSV). An enabled stage with no work is a valid zero, which is different from missing instrumentation.

| Stage       | Scope                                                                                                                                                                        |
| ----------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `backdrop`  | Complete live/cached blur or backdrop-material invocation, including preparation, masking and composition. Calls help distinguish combined title/client from separate paths. |
| `blur`      | Downsample/upsample pyramid draws, excluding the fused final native upsample. Includes cache builds when they occur.                                                         |
| `material`  | Backdrop shader draw into the intermediate: frosting-only or full glass.                                                                                                     |
| `composite` | Final mask/stencil and compositing work; includes native blur's fused final upsample when used. Excludes later client-content drawing.                                       |

The report adds per-frame stage sums summarized as median/p95/p99, mean calls per frame, `stage_timed_frames` and `missing_stage_timers`. `backdrop` **contains** the other stages for ordinary live windows: do not sum all four. Background-cache pyramid builds can occur outside a `backdrop` invocation. The stage timestamps measure GPU timeline intervals, including CPU submission gaps and query overhead, not exclusive GPU-busy counters. They cover timed output passes, not separately untimed capture passes. No attribution to title-bar sharing or shader arithmetic should be made from whole-frame medians alone.

Raw `metrics/frames-*.csv`, `metrics/presents-*.csv`, `phases.jsonl`, configuration files, compositor/client logs, build options, source/binary hashes, both shader snapshots and the driver snapshot are retained. Failed runs retain `failure.txt`; failed commits or active phases with no frames invalidate the summary. A `contamination.json` marker invalidates every phase in both CSV/JSON and the printed report, even if the workload completed. Earlier reports can be retained separately while raw measurements remain unchanged. Missing timing support is explicitly reported, never treated as zero cost. A zero buffer count in an active blur, frosting or glass phase also invalidates the run. Stage columns remain empty when reporting older runs without stage instrumentation.

Recreate the text report after exit:

```sh
./tools/glass-benchmark --report build-debug/glass-benchmark/<run>
```

The old offscreen fixture uses `build-debug/umbrielfx/umbrielfx-glass-test` (build that target separately). For the complementary GPU timestamp microbenchmark and reproducible flat-boundary/gradient/bright-line captures, use the existing renderer fixture:

```sh
nix develop --command bash tests/glass/compare.sh /tmp/glass-gpu-comparison
```

Its timestamps surround a full scene render with explicit completion waits. They include GPU timeline gaps during CPU submission and are not pure shader execution time. It compares the exact original shader, native live blur and glass at 640×400, 960×600 and 1440×900, and verifies fractional scales and transforms. This is separate from TTY presentation testing.

## Checks without leaving the desktop

```sh
./tools/glass-benchmark --prepare
nix develop --command tools/glass-benchmark --headless-smoke --captures
nix develop --command tools/glass-benchmark --headless-smoke --stage-timings
python3 -m unittest discover -s tests/glass -p 'test_*.py'
```

The headless smoke test uses an isolated runtime directory and process group, does not connect to the host session bus, and exercises all 48 realistic combinations with smaller windows and short intervals. It validates the driver and idle behaviour; its timings are not a physical-display performance verdict.

The TTY launcher refuses an existing graphical session or active compositor service. It shares the launch lock and TTY checks with `glass-session`, so the two cannot run concurrently, but creates no service override. Its private runtime directory and owned process group are cleaned up on completion or interruption. To interrupt, switch back to the launching TTY and press Ctrl+C. The benchmark is not `umbriel.service`, so stopping that user service will not stop this direct session.
