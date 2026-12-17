# Shared material passes

The prototype keeps text and client content above decorative shaders. Glass, window shaders and the border-linked overlay use one runner, with a shared native blur input and a single final shape/alpha mask. The existing titlebar/client attachment supplies one coordinate system. Screen shaders still process the finished scene.

```mermaid
flowchart LR
  A[Live backdrop] --> B[Optional native blur]
  A --> C[Glass / backdrop passes]
  B --> C
  C --> D[Window passes]
  D --> E[Border-linked overlay passes]
  E --> F[Final mask]
  F --> G[Title foreground and client surfaces]
  G --> H[Existing output shader]
```

The selectors stay compatible: `backdrop_effect` chooses glass/material, `window_effect` chooses the window chain, and a border's `overlay` chooses its independently gated final chain. A preset accepts `passes = [{ shader = "first.glsl" }, { shader = "second.glsl" }]`; legacy `shader` means one pass. The bundled `glass-multipass` example separates refraction from tint/highlights. Regular `glass` stays one pass.

Each pass can read the preceding result, original backdrop and shared blur independently. Feedback history belongs to the individual pass, output and capture role. Tail-only time/audio readers participate in scheduling. Any missing or invalid pass disables the whole preset; fixing the file reloads the complete chain. See [the user contract](../user/effects.md#material-passes) and [implementation](effects.md#slot-modes).

## Measured cost

Measured on 2026-12-15: NVIDIA GeForce RTX 5060 Laptop GPU, NVIDIA 620.85.02, OpenGL ES 3.2, debug build. The fixture uses a 1920×1080 output, translucent client with opaque foreground strokes, and the thin-line background. Each process warms for 10 frames and measures 200 full scene submissions. Two rounds run cases in opposite orders. These are whole-frame GPU timestamp intervals, including driver/submission gaps, not exclusive shader-busy time or a full desktop interaction benchmark.

The table reports the mean of the two run medians in milliseconds. “Before” is the preserved pre-multipass renderer fixture. Four/eight passes mean the original glass shader followed by identity passes, measuring chain overhead rather than four/eight complex materials.

| Window   | Before: one pass | New: one pass | Split glass: two passes | Four passes | Eight passes |
| -------- | ---------------: | ------------: | ----------------------: | ----------: | -----------: |
| 640×400  |           0.1244 |        0.1245 |                  0.1305 |      0.1407 |       0.1609 |
| 960×600  |           0.1473 |        0.1472 |                  0.1593 |      0.1779 |       0.2085 |
| 1440×900 |           0.1976 |        0.1975 |                  0.2240 |      0.2607 |       0.3194 |

Single-pass differences are below 0.2% in this sample. Splitting the glass shader costs approximately 5%, 8% and 13% at the three sizes. Multipass adds flexibility and independent feedback; it does not make an already efficient shader faster. Keep regular glass in one pass unless a separate stage serves a purpose.

The p95 values vary substantially between repetitions: the new single pass spans 0.264–0.498 ms and split glass 0.262–0.586 ms across the matrix. Do not infer a tail-latency improvement from this short run. [Raw per-run medians/p95 and memory](glass-backdrop-results/material-passes/timings.csv), [environment](glass-backdrop-results/material-passes/environment.txt).

Tracked scratch payload is **10.38 MiB** for one pass, **18.29 MiB** for two, and **26.20 MiB** for four/eight. Each additional reusable 1920×1080 RGBA8 target costs 7.91 MiB; at most two are added for a chain. These buffers currently use the whole render target's dimensions, including for small windows. Counts exclude swapchains, other composition storage, driver overhead and optional feedback history. They describe this fixture, not the memory of every window or complete desktop.

## Validation and limits

- All 96 renderer regressions passed before the final snapshot transfer; the six focused config/renderer checks passed after it, including independent feedback and copied window/overlay slots.
- Twelve compositor checks passed, covering shared title/client coordinates, alpha/corners, native raw/blur inputs, capture policy, focus, overview, shader reload/failure/repair, tail-only frame scheduling and renderer recovery.
- Split glass passed incremental-versus-full redraw and capture checks at scales 1, 1.25 and 1.5 with all eight output transforms: [24-case verification](glass-backdrop-results/material-passes/verification.log).
- The old and new single-pass images are pixel-identical at all three measured sizes. Four/eight identity chains are also identical. Split glass differs by at most **one 8-bit channel value**, consistent with its intermediate quantization: [pixel comparison](glass-backdrop-results/material-passes/quality.json).

The prototype supports bounded sequential passes, not named graph edges or per-pass resolutions. Glass and window kinds retain their own GLSL entry points. A window-only chain can run without blur; opaque client pixels still cover it. Closing snapshots retain frozen window/overlay chains on the copied client rectangle and continue to omit live glass. This existing close-snapshot limitation is not resolved by multipass. Isolated window captures retain their own material input and do not capture the desktop backdrop.

## Reproduce

From the repository root, inside `nix develop`:

```sh
meson compile -C build-debug -j 3 umbriel umbrielfx-glass-test
python3 tests/glass/material.py /tmp/material-results --baseline /path/to/preserved/glass-before
bash tests/harness/check.sh build-debug/umbriel effect/material_frame -j 1 -v
UMBRIEL_GLASS_INPUT=1 UMBRIEL_GLASS_VERIFY=1 \
  UMBRIEL_MATERIAL_TAIL=examples/effects/backdrop/glass-multipass/finish.glsl \
  build-debug/umbrielfx/umbrielfx-glass-test \
  examples/effects/backdrop/glass-multipass/refract.glsl 321 211 1.25 1 2 /tmp/material.ppm 32
```

Omit `--baseline` to measure only the current implementation. Preserve the old executable before rebuilding to make a local comparison. The benchmark writes CSV, GPU logs and PPM captures. Original run artifacts and preserved executables are local in `work/material-prototype-checkpoint`; only small measurement/validation records accompany this document.
