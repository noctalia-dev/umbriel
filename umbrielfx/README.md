# umbrielfx

Umbriel's scene graph and GLES2 renderer, a hard fork of [wlrfx/scenefx](https://github.com/wlrfx/scenefx).

## Layout

| Path                  | Contents                                                                 |
| --------------------- | ------------------------------------------------------------------------ |
| `include/umbrielfx/`  | Public API, the only headers the compositor sees                         |
| `internal/`           | Private headers, not on the compositor's include path                    |
| `render/`             | EGL setup, color transforms, pixel formats                               |
| `render/fx_renderer/` | GLES2 renderer, render passes, effect programs, shaders                  |
| `types/`              | Scene graph, output helpers, blur and clip state                         |
| `util/`               | Helpers shared inside the library                                        |
| `tests/`              | Color transform, effect program, scene ABI, and frame pacing regressions |

## Building

The root `meson.build` pulls this directory in with `subdir('umbrielfx')` and links the resulting archive into the compositor. Its tests run in the `umbrielfx` suite:

```sh
meson test -C build --suite umbrielfx
```

Renderer creation owns a DRM file descriptor, which no suite test can check without a GPU. `tests/renderer.c` builds as the `umbrielfx-renderer-test` tool for that, run by `just gpu-test`. Run it after a wlroots bump and after any change to `render/egl.c`, `render/egl_gbm.c` or the `fx_renderer_create_*` entry points: it is the only check that catches a renderer that leaks the descriptor, adopts a descriptor it should have duplicated, or stops working once a sibling renderer is destroyed.

## Review status

Umbriel's additions are only partially inspected, not audited. Treat their error paths as unproven until a test covers them.

## Constraints

- Compiled against wlroots' private struct layouts (`-DWLR_PRIVATE=`), so it is pinned to one wlroots minor series.
- C, not C++. Its compiler flags stay on the `umbrielfx_lib` target and must not reach the compositor's C++23 translation units.
- Shaders are embedded as generated char arrays, so an installed binary never locates shader data files at runtime.
- Replaces wlroots' scene graph completely: every helper that creates or destroys scene nodes or scene outputs lives here, and borrowing one from `libwlroots` is a bug. `umbrielfx_scene_check_helpers()` refuses to start when one does.
- Structs that wlroots also declares stay a strict prefix extension: fields Umbriel adds go after every wlroots field. `tests/abi.c` enforces it.

  Both rules exist for the same reason: umbrielfx's scene structs are larger than wlroots', so a node allocated by `libwlroots` is read past its end. Distributions that link wlroots with `-Bsymbolic-functions` (Debian, Ubuntu) bind wlroots' internal calls inside `libwlroots`, so a borrowed helper there silently allocates wlroots-sized nodes.
- `types/scene/capture.c` owns the scene-node image capture helper, adapted from wlroots 0.20.2, so capture outputs use this fork's scene implementation. `umbrielfx_scene_capture_source_set_scale` changes physical capture resolution while scene geometry stays logical. Compare the upstream helper when updating wlroots. Active sources refresh without requiring a client commit; idle sources store the requested scale until capture starts.
- Unprofiled SDR outputs, implicit surfaces, and compositor-defined colors use the sRGB transfer curve. On PQ and gamma 2.2 outputs, implicit surfaces and compositor-defined colors decode with gamma 2.2, and SDR captures encode with it by default. A PQ output can select piecewise sRGB with `sdr_transfer`, which applies consistently to implicit content, compositor colors, effect controls, and SDR capture encoding. The policy lives in an output addon independent of renderer resources. Explicit transfer functions retain their declared meaning, including the piecewise sRGB curve requested by `compound_power_2_4`. Scene buffers keep zero as the unspecified transfer function so the renderer can distinguish it from explicit sRGB. Color-managed SDR clients are offered gamma 2.2 and their tagged buffers are converted through the linear FP16 path.
- A window's desktop and capture scenes share its `wlr_surface`, so `types/scene/surface.c` updates only its own scene's output memberships and skips suspended outputs when picking the frame-pacing output. Otherwise capture replaces the desktop output in `current_outputs` and the client waits for frame callbacks that never arrive. Keep it aligned with [wlroots 0.20.2 surface.c](https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/0.20.2/types/scene/surface.c); `tests/capture_pacing.c` covers it.
- Effect slots come in two classes. Transient (animation) slots keep the scene-wide policy: no scanout, no opaque culling, whole-output damage while one runs. Persistent (window, overlay, border) slots exempt only their own subtree from culling, damage only their drawn bounds, and veto scanout only on outputs where they draw. `tests/effects.c` covers culling and damage isolation.

## License

MIT, see `LICENSE`. Copyright is held by the SceneFX and wlroots contributors listed there, plus Umbriel contributors.
