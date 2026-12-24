# Effects

Effects are GLSL programs Umbriel runs on animation events, on window borders, behind windows and layer surfaces, on whole outputs, and around the pointer. Every effect is off until you select one. Umbriel ships a small set; each is a preset you include and then name where it should apply.

## Use a bundled effect

Bundled presets install under `share/umbriel/effects/<kind>/<name>/`. Include a preset's `effect.toml`, then select its name. For an installation under `/usr`:

```toml
[include]
files = [
  "/usr/share/umbriel/effects/border/pulse/effect.toml",
  "/usr/share/umbriel/effects/animation/reveal/effect.toml",
]

[effects]
border = "pulse"

[animation.windows_in]
effect = "reveal"
```

Including a file only makes its preset available. The `border` and `effect` selectors are what turn it on. If your configuration already has an `[include]` table, append the paths to its `files` array and add the selectors to your existing `[effects]` and `[animation.windows_in]` tables rather than repeating the tables.

On NixOS, see [Using bundled effects](installation.md#using-bundled-effects) for the path to use instead of `/usr/share`.

Bundled presets:

| Preset         | Kind      | Selector                                                                                                                                   |
| -------------- | --------- | ------------------------------------------------------------------------------------------------------------------------------------------ |
| `reveal`       | animation | `[animation.windows_in] effect = "reveal"` (also `windows_out`)                                                                            |
| `squash`       | animation | `[animation.windows_move] effect = "squash"`                                                                                               |
| `pulse`        | border    | `[effects] border = "pulse"`                                                                                                               |
| `audio`        | border    | `[effects] border = "audio"`; brightness follows the lowest external spectrum band.                                                        |
| `glass`        | backdrop  | `[[window_rule]] backdrop_effect = "glass"`; smooth native frosting with a rounded refractive bevel.                                       |
| `liquid-glass` | backdrop  | Select `backdrop_effect = "liquid-glass"` in a window or layer rule for configurable clear or frosted [liquid glass](#liquid-glass).       |
| `scanlines`    | window    | `[effects] window = "scanlines"`                                                                                                           |
| `vignette`     | screen    | `[effects] screen = "vignette"`                                                                                                            |
| `glow`         | cursor    | `[effects] cursor = "glow"`                                                                                                                |
| `trail`        | cursor    | Noctalia-inspired purple, lavender and moon-yellow motion tail; include `cursor/trail/effect.toml`, then set `[effects] cursor = "trail"`. |
| `trail-path`   | cursor    | Two-second curved tail coloured along its length; include `cursor/trail-path/effect.toml`, then set `[effects] cursor = "trail-path"`.     |

[Capture protection](window-rules-behavior.md#hide-a-window-from-screenshots) always omits protected windows, regardless of `effects.in_capture`.

## Turn a default off for one window or output

Set a selector to `""` to select nothing. A window rule or an output table can replace the default by name or switch it off with `"off"`:

```toml
[effects]
border = "pulse"
screen = "vignette"

[[window_rule]]
match.app_id = "^mpv$"
border_effect = "off"
window_effect = "scanlines"

[output."HDMI-A-1"]
screen_effect = "off"
```

`border_effect`, `window_effect`, and `backdrop_effect` follow the usual window-rule merging: the last matching rule that sets a key wins. The cursor effect has no per-window or per-output override.

To keep the audio border on the focused window and an unfocused audio player, include the `audio` border preset and use:

```toml
[effects]
border = "audio"

[[window_rule]]
match.app_id = "^io[.]github[.]nokse22[.]high-tide$"
border_effect_unfocused = true
```

A window rule's `border_effect_unfocused` accepts `true` or `false` and overrides `[effects].border_unfocused`. Omission inherits the global setting; the last matching rule that sets it wins. It controls whether the selected effect can draw without focus, including on overview cards. Use `border_effect` to select a different preset and `match.is_focused` to select it by focus state. Decoration, urgency, and fullscreen restrictions still apply.

## Settings

`[effects]`:

| Key                | Default | Description                                                                                                                                                                                               |
| ------------------ | ------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `border`           | `""`    | Border preset or pool for the focused window, and for eligible unfocused windows allowed by `border_unfocused` or a window rule's `border_effect_unfocused`.                                              |
| `window`           | `""`    | Window preset or pool applied to every window.                                                                                                                                                            |
| `screen`           | `""`    | Screen preset or pool applied to every output.                                                                                                                                                            |
| `screen_cast`      | `""`    | Screen preset or pool that replaces `screen` on an output while a client captures that output whole, as a portal screen share does. Other outputs keep theirs. It reaches viewers only with `in_capture`. |
| `cursor`           | `""`    | Cursor preset or pool, shared across outputs.                                                                                                                                                             |
| `max_fps`          | `0`     | Cap, 0 to 240, for frames drawn only because an effect animates. `0` follows each output's refresh rate.                                                                                                  |
| `in_capture`       | `false` | Include backdrop, window, screen, and cursor effects in screencopy and image-copy captures. Border effects always appear. Raw export-DMA-BUF is not advertised; use screencopy or image-copy clients.     |
| `border_unfocused` | `false` | Draw the border effect on decorated, non-urgent, non-fullscreen windows without focus. Window rules can override this with the boolean `border_effect_unfocused`.                                         |

Where each kind draws:

- **animation** binds to an animation event through `[animation.<event>] effect = "<name>"`. The event's `enabled`, `duration_ms`, and `curve` still own its timeline; see [Animation](animation.md#custom-effects).
- **border** draws on the focused window's border ring while the window is decorated, not fullscreen, and not urgent; with `[effects].border_unfocused = true` or `border_effect_unfocused = true` in a matching window rule, it also draws on eligible unfocused windows. A rule's explicit `false` keeps that window's effect focused-only. `padding` reserves transparent space around the ring for the effect to paint into.
- **window** draws between the window's glass/blur backdrop and its client surfaces, regardless of focus, including undecorated and fullscreen windows. Window shaders and border-linked overlays decorate the background; opaque text, images, and other client content are drawn afterwards and remain unchanged. The effect is visible through transparent client pixels; a fully opaque client covers it. It follows the window through opening, closing, moving, workspace switches, and the overview. A floating window with client-side decorations and `corner_radius = 0` has no rounding to mask against, so the effect also shades the transparent margin the client draws around such a window.
- **backdrop** replaces the built-in blur behind a window or layer surface with a custom shader selected by `backdrop_effect` in a window or [layer rule](layer-rules.md#backdrop-shaders). It works with built-in blur disabled and leaves the client contents above it. See [Backdrop shaders](#backdrop-shaders).
- **screen** draws over the whole output after everything else, except the cursor effect and the software cursor.
- **cursor** draws in a square of `radius` logical pixels around the pointer (`0` covers the whole output), after the screen effect, only on the output currently holding the pointer, clipped at that output's edges. It runs before the software cursor is drawn and never shades the cursor image, and never affects a hardware cursor. It hides when the compositor hides the pointer; a client that hides its own cursor image does not by itself turn the effect off. Motion-history shaders expand the rectangle to cover the retained path, with `radius` padding.

The session lock detaches screen and cursor effects and never shades the lock surface.

## Define a preset

`[effects.preset.<name>]` defines one preset. `kind` is required; `shader` is a GLSL file relative to the TOML file that names it. The file is watched and reloads with the configuration; a missing or unreadable file reports a diagnostic and leaves the preset inert until the file appears, and a preset without `shader` or `passes` is inert as well.

Presets and pools share a namespace. Names must be non-empty, cannot be `off`, and cannot contain `/`, which separates an action selector from its target. A colliding pool is rejected while the preset remains valid, with diagnostics pointing to both declarations.

| Key               | Kinds            | Default  | Description                                                                                                          |
| ----------------- | ---------------- | -------- | -------------------------------------------------------------------------------------------------------------------- |
| `kind`            | all              | required | `animation`, `border`, `window`, `backdrop`, `screen`, or `cursor`.                                                  |
| `shader`          | all              | none     | Path to the GLSL source, at most 256 KiB. Single-pass form; mutually exclusive with `passes`.                        |
| `passes`          | window, backdrop | none     | Ordered array of 1–8 `{ shader = "file.glsl" }` tables. Each source has the same 256 KiB limit.                      |
| `palette`         | all              | `false`  | Supply `[colors]` accent and status colors to the program.                                                           |
| `padding`         | border           | `0`      | Transparent space around the ring the effect may paint, 0 to 1024.                                                   |
| `speed`           | border           | `1.0`    | Multiplier on `umbriel_time`, 0 to 10. `0` holds `umbriel_time` at zero.                                             |
| `animated`        | border           | `true`   | `false` freezes `umbriel_time` at zero.                                                                              |
| `overlay`         | border           | `""`     | A window preset drawn after the window shader, below client content, while the border effect applies.                |
| `light.spread`    | border           | `80`     | How far light from the ring spills, 1 to 256 logical pixels. Defining `[effects.preset.<name>.light]` enables light. |
| `light.intensity` | border           | `1.0`    | Light gain, 0 to 4.                                                                                                  |
| `light.threshold` | border           | `0.5`    | Brightness a ring pixel needs before it emits, 0 to 1.                                                               |
| `radius`          | cursor           | `0`      | Padding around the pointer (or retained motion path), 0 to 4096; `0` covers the output.                              |

Border light is built from the ring in buffer pixels, so the same preset's brightness differs across output scales. The light itself stacks below panels and pinned windows, above a window being dragged.

Keys that do not belong to a preset's kind are reported as unknown. Defining the same preset name in two files is an error.

```toml
[effects.preset.tint]
kind = "window"
shader = "tint.glsl"
palette = true

[effects]
window = "tint"
```

## Material passes

Window and backdrop presets accept an ordered chain. Existing `shader = "file.glsl"` presets remain single-pass presets:

```toml
[effects.preset.glass-multipass]
kind = "backdrop"
passes = [{ shader = "refract.glsl" }, { shader = "finish.glsl" }]

[effects.preset.glass-multipass.backdrop_input]
blur_radius = 5
blur_passes = 3
padding = 32
include_title_bar = true
```

The bundled `glass` preset keeps its shading in one pass because splitting a shader adds texture traffic; multipass provides composition, not an automatic speedup.

The draw order is **backdrop/optional native blur → backdrop passes → window passes → border-linked overlay passes → title-bar foreground and client surfaces**. Screen effects remain above the finished scene. The overlay retains the border's focus, animation and speed controls. With attached title-bar glass, all three material stages share the combined frame rectangle; separate title bars retain their own coordinates. Without an enabled glass/blur node, window and overlay chains run below the client on its surface rectangle.

They also use that surface path when the backdrop has a region clip or native blur is fading, so a client's partial blur request or a focus-dependent blur rule cannot restrict the independent effects. On this path, `umbriel_sample` reads the already-composited backdrop, while the raw and blurred helpers both read that same input.

In each pass:

- `umbriel_sample(uv)` reads the preceding pass. The first backdrop pass starts from the raw scene; the first window pass starts from glass/native blur when available, otherwise the scene beneath the client.
- `umbriel_sample_backdrop(uv)` reads the original scene input, unaffected by earlier material passes.
- `umbriel_sample_blurred(uv)` reads the shared native blur input, or the raw scene when blur is unavailable. These two helpers are also available to window shaders.
- `umbriel_sample_previous(uv)` reads **that pass's** result from the preceding frame. Histories are separate per pass, output and capture role. Reloading a chain resets its histories.

Every file uses its preset's entry point (`window` or `backdrop`). Time, audio and palette inputs apply to each pass; a time reader in any pass participates in scheduling. An invalid pass makes the whole preset inert; an edit to any pass reloads the chain. The final window shape and alpha mask are applied once. Each preset supports up to eight passes, with at most two reusable intermediate targets for the combined chain, plus any requested feedback history. Intermediates use the current render target's dimensions, so large outputs increase memory cost even for small windows. There are no named outputs, arbitrary graph edges, or per-pass resolution controls.

Closing snapshots retain window/overlay chains with frozen clocks on the copied client rectangle. They continue to omit custom glass backdrops, matching the existing snapshot behavior. Isolated window captures use their own underlay input and never copy the desktop backdrop.

## Pools

A pool chooses a stable preset for each owner before its first rendered frame:

```toml
[effects.pool.borders]
kind = "border"
choose = ["pulse", "quiet"]
selection = "unused_first"

[effects]
border = "borders"
```

Define or include the `pulse` and `quiet` border presets separately.

| Key         | Required/default | Meaning                                     |
| ----------- | ---------------- | ------------------------------------------- |
| `kind`      | Required         | `border`, `window`, `screen`, or `cursor`.  |
| `choose`    | Required array   | Ordered names of presets of that kind.      |
| `selection` | `unused_first`   | `unused_first`, `round_robin`, or `random`. |

`unused_first` chooses the least-held member, breaking ties in list order. `round_robin` hands out members in order and wraps. `random` makes a uniform random choice. Invalid or duplicate members are dropped individually, keeping the first valid occurrence. A missing/non-array `choose`, invalid policy, or an animation or backdrop kind rejects the pool. An empty pool is inert and can be selected, but cannot be cycled. Pools cannot contain pools.

Pools are accepted by the four `[effects]` selectors, window rules' `border_effect`/`window_effect`, output `screen_effect`, and matching runtime actions. Animation bindings, border `overlay`, and window-rule `backdrop_effect` remain preset-only. Definitions and references may be in different included files. Inspection keeps declaration order: included files before their including file, and source order within each file. Members keep `choose` order.

Each mapped window owns independent border and window slots; each present output owns a screen slot; the session owns one cursor slot. Holdings count only unsuppressed owners assigned from that same pool. Hidden/scratchpad windows, unfocused borders, disabled outputs, and failed/inert programs still hold members. Plain presets, other pools, overlays, and closing snapshots do not count.

Visibility and drawing gates do not allocate. A focus rule that changes the winning selector resolves that selector. An unchanged selector retains its member. On a pool change, a valid remembered member for the destination wins, then the current member if it belongs to that pool, then a new policy pick. Returning to a pool can therefore share a member with a newer window. Releasing a holding never redistributes other owners.

## Runtime selection

The sixteen [effect actions](actions.md) operate independently on window, border, screen, and cursor slots:

```sh
umbriel msg effect-window-set scanlines
umbriel msg effect-border-cycle borders
umbriel msg effect-window-toggle
umbriel msg effect-window-reset
umbriel msg effect-screen-set vignette --output HDMI-A-1
umbriel msg effect-cursor-set glow
```

Window/border actions default to the focused window; screen actions use the preferred output. Set and cycle accept a target as `--window <window-id>` or `--output <output>`; output names may contain slashes. An unnamed targeted cycle is `effect-window-cycle --window <window-id>`. Toggle/reset take an optional target as a plain word. Cursor actions have no target. Explicit screen targets can address present disabled outputs; their cached selection is visible when they are enabled again.

`set <name>` installs a runtime override, clears suppression, and makes a fresh policy pick for a pool. `cycle [pool]` advances through that pool (or the underlying current pool), installs an override, and clears suppression. If the current member is absent from the requested pool, cycle uses its policy. One-member pools cycle successfully; empty pools report `pool is empty`.

`set off` suppresses without replacing the selector or losing history; repeating it does nothing further. Toggle flips suppression when a member exists and can always unsuppress, even if a reload made the selection empty. Toggling an empty, unsuppressed slot succeeds without changing it. Suppression releases the holding and also hides a border's overlay. Rules/reloads continue updating the underlying selection while suppressed. `reset` clears the override, suppression, history, and cached assignment, then resolves configuration afresh.

Runtime overrides take precedence over rules and defaults. Invalid names, kinds, targets, or payloads fail without changing selection or policy state. A valid inert or failed program remains selected and renders plainly.

Unrelated reloads and renderer recovery retain assignments. Effects reloads prune invalid history, retain still-valid members, and drop deleted/wrong-kind runtime overrides with an owner-specific diagnostic, preserving suppression. Unmap clears the window's state after copying closing visuals; remap starts fresh. Output disable retains state, but disconnect/reconnect starts fresh. Runtime state is not written to disk.

## Inspect selections

`umbriel effects` prints presets with program states, pools with exact hold counts, the cursor selection, and window/output owners. `--json` provides the same data for scripts. States are `inert`, `unreferenced`, `failed`, and `compiled`. Only reached pools compile their members. Named keybinds and enabled hot corners are prepared before their first trigger; an IPC-only name compiles synchronously on first selection. Suppressed runtime overrides remain roots; inactive pool history does not.

`umbriel windows --json` and `subscribe windows` include `border_effect` and `window_effect` with `name`, `pool`, `source` (`default`, `rule`, or `runtime`), and `suppressed`; borders also expose `overlay`. Inspection never picks, compiles, or binds. Screen assignments are in `effects`, not `outputs`. See [IPC](ipc.md).

## Write a shader

Sources are GLSL ES 1.00 fragment code without `#version`, `main`, or precision qualifiers. Each kind defines one entry point that receives `uv`, normalized over the drawn rectangle with `(0, 0)` at the top left, and returns premultiplied RGBA:

| Kind      | Entry point               |
| --------- | ------------------------- |
| animation | `vec4 animation(vec2 uv)` |
| border    | `vec4 border(vec2 uv)`    |
| window    | `vec4 window(vec2 uv)`    |
| backdrop  | `vec4 backdrop(vec2 uv)`  |
| screen    | `vec4 screen(vec2 uv)`    |
| cursor    | `vec4 cursor(vec2 uv)`    |

Every kind sees:

| Name                               | Meaning                                                                                                                                                                                                                                                                          |
| ---------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `umbriel_sample(vec2 uv)`          | The input under the drawn rectangle: the captured window for animations, the native ring for borders, the unblurred pixels behind the window for backdrops, the pixels already on screen for window, screen, and cursor effects.                                                 |
| `umbriel_sample_previous(vec2 uv)` | This effect's previous result. Using it allocates two extra buffers for each window or output it runs on.                                                                                                                                                                        |
| `umbriel_size`                     | Drawn width and height in effect logical pixels, before overview zoom.                                                                                                                                                                                                           |
| `umbriel_scale`                    | Buffer pixels per effect logical pixel, including overview zoom.                                                                                                                                                                                                                 |
| `umbriel_expand`                   | How far the drawn rectangle extends past the window on each side, as a fraction of its width and height. `(0, 0)` except for an animation running while drag physics deforms the window.                                                                                         |
| `umbriel_time`                     | Seconds on the animation clock, times the border's `speed`. Held as a single-precision float that is never wrapped, so fine time-based motion loses precision after long uptimes. `sin` and `cos` reduce their argument to one revolution, so they stay correct at large angles. |
| `umbriel_palette_count`            | `4` for palette presets, `0` otherwise.                                                                                                                                                                                                                                          |
| `umbriel_palette_at(float t)`      | The palette color at `t`, blended between neighboring colors from the wrapping sequence `accent_primary`, `accent_secondary`, `warning`, `error`. Transparent black when there is no palette.                                                                                    |
| `umbriel_audio_spectrum(position)` | Interpolated spectrum intensity from 0 to 1, or 0 without a feed. See [Audio input](#audio-input).                                                                                                                                                                               |
| `umbriel_audio_available()`        | `1` while the feed has fresh snapshots, otherwise `0`. See [Audio input](#audio-input).                                                                                                                                                                                          |

Animations add `umbriel_progress`, `umbriel_clamped_progress`, `umbriel_linear_progress`, `umbriel_direction`, and `umbriel_random_seed` ([Animation](animation.md#custom-effects)); workspace reveal shaders also read the incoming scene with `umbriel_sample_incoming(vec2 uv)` ([Workspace reveal](animation.md#workspace-reveal)). Borders add `umbriel_border_hole` (the client rectangle in `uv`), `umbriel_border_radius` (its corner radii in logical pixels), and `umbriel_border_distance(vec2 uv)`, the signed distance in logical pixels to the client rectangle, negative inside it; the client hole is always cut out of a border's result. Cursor effects add `umbriel_pointer`, the pointer position in `uv`. Motion-aware cursor shaders can read `umbriel_pointer_count` (0–8) and `umbriel_pointer_history[8]`, oldest first. Each `vec4` contains position in the same `uv` coordinates, age in seconds, and a reserved component. Samples expire after 300 ms; older samples are spaced approximately 32 ms apart while the newest tracks each motion event. The drawn rectangle encloses the samples plus `radius` padding, so use `umbriel_size` to calculate distances in logical pixels. History resets on hide, output crossing, lock and program changes. Reading motion history requests frames only while samples remain; reading `umbriel_time` still requests continuous frames. No history buffers are allocated for this input.

For a longer tail, read `umbriel_pointer_path[64]` instead of `umbriel_pointer_history`. This opts into a two-second history with up to 64 samples at the same approximate 32 ms spacing. `umbriel_pointer_count` reports the active path length. The fourth component is a stable birth phase in seconds (wrapping every 60 seconds), useful for retaining a sample's colour and particle seed. Positions and ages have the same units as short history. Long paths follow the same expiry, damage, frame gating and reset rules.

The bundled `trail` uses a fixed Noctalia-inspired palette, independent of the desktop theme. Its colours can be edited in `cursor/trail/shader.glsl`. Both `trail` and `trail-path` draw a Catmull-Rom curve through the samples, so fast circles stay round; `trail-path` reads `umbriel_pointer_path` and is the starting point for longer tails.

### Audio input

Every effect kind can read `umbriel_audio_spectrum(position)` and `umbriel_audio_available()`. An [external analyser](ipc.md#audio-input) supplies 64 bands from 0 to 1. Position is clamped to `[0,1]` and linearly interpolates between entries at `position * 63`, from the lowest to the highest band. Band values are quantized to 8-bit intensity before interpolation. It is a normalized low-to-high coordinate, with no promised Hz centers or edges. Availability tracks receipt of fresh snapshots, including all-zero input from silence or idle capture. All bands and availability are zero without a feed. Bands represent visual intensity, not calibrated loudness. The analyser chooses the audio source and smoothing.

Shaders can sample a band or aggregate the spectrum according to the effect's needs. For example, `umbriel_audio_spectrum(0.0)` reacts to the lowest band.

Audio works without `umbriel_time`; `animated` and `speed` only affect time. Changed input redraws visible consumers at `max_fps`. Identical input does not request frames. Each output holds its snapshot between eligible frames, and all passes of a composition, including closing copies, use that value. Existing `in_capture` behavior applies.

Include `border/audio/effect.toml` from the installed effect directory and select `border = "audio"` for a simple example. It remains dim without a feed.

### Backdrop shaders

Select a backdrop preset with a window rule:

```toml
[effects.preset.glass]
kind = "backdrop"
shader = "glass.glsl"

[[window_rule]]
match.app_id = "^foot$"
backdrop_effect = "glass"
```

For example, `glass.glsl` can tint the raw backdrop:

```glsl
vec4 backdrop(vec2 uv) {
  vec4 color = umbriel_sample(uv);
  return vec4(mix(color.rgb, vec3(0.15, 0.3, 0.5), 0.25), 1.0);
}
```

`umbriel_sample()` reads the scene behind the window before built-in blur, noise, brightness, contrast, or saturation. The shader replaces that blur; it can implement its own blur by sampling neighboring coordinates. Window contents are composited afterwards. The effect follows the window's existing backdrop clipping, corners, and transparency mask. It uses the live scene, including overlapping windows, regardless of `blur_optimized`. The selected preset also applies behind translucent Umbriel title bars and descendant XDG popups, including nested popups. This inheritance works with `blur` and `blur_popups` disabled. Layer-surface popups do not inherit a window preset. Fully opaque windows need no backdrop draw unless compositor opacity makes them translucent. `effects.in_capture` controls whether captures include the custom shader. It follows live windows and overview cards. Client and title-bar closing snapshots omit custom backdrops.

The last matching rule that sets `backdrop_effect` wins. Set it to `"off"` or `""`, or remove the selection, to disable the custom shader. Native blur then follows the usual blur settings. Missing or invalid shaders also fall back to those settings. An unselected preset adds no backdrop rendering or animation work.

Backdrop selection is preset-only, with no global selector or runtime selection action. Client areas and title bars share coordinates when `include_title_bar` attaches them; otherwise each has its own coordinates. Popups remain independent. Existing `umbriel_sample` sampling is limited to that surface's rectangle. The native-blur inputs below can also sample a declared surrounding margin; desktop-coordinate uniforms are not exposed.

### Glass backdrop inputs

The bundled `backdrop/glass/effect.toml` preset uses native downsampled blur for smooth frosting, then refracts the blurred scene through a rounded bevel before the client is composited. Raw scene sampling is also available to custom materials. It adds no time input and requests no continuous frames. Include the preset, then select `backdrop_effect = "glass"` in a window rule. Set `corner_radius = 10` to match the example bevel and choose `blur_ignore_alpha` below the client background alpha.

```toml
[effects.preset.glass]
kind = "backdrop"
shader = "shader.glsl"

[effects.preset.glass.backdrop_input]
blur_radius = 5
blur_passes = 3
padding = 32
include_title_bar = true
```

| Key                                | Default | Meaning                                                                                                                                                                 |
| ---------------------------------- | ------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `backdrop_input.blur_radius`       | `0`     | Native blur radius in logical pixels, 0–16. Zero disables the additional blur input. This is a dual-Kawase kernel parameter, not Gaussian sigma.                        |
| `backdrop_input.blur_passes`       | `3`     | Native downsample levels, 1–5. The result stays at half resolution, sampled bilinearly by the material.                                                                 |
| `backdrop_input.padding`           | `0`     | Maximum displacement outside the surface, 0–256 logical pixels. Kernel support is added internally. This is sampling space, not space the shader may paint.             |
| `backdrop_input.include_title_bar` | `false` | Shade a translucent compositor title bar and its client as one frame, with a faint separator. The client alpha mask and title-bar alpha eligibility remain independent. |

`umbriel_sample_backdrop(uv)` and `umbriel_sample_blurred(uv)` use the same surface-normalized coordinates as `umbriel_sample(uv)`, including after output rotation and fractional scaling. The new helpers accept coordinates outside `[0,1]` within the declared padding. They clamp at the available scene boundary, not at the window edge. For example, offset both inputs by `normal * displacement / umbriel_size`, then mix and tint their premultiplied RGBA results. Without enabled blur, the blurred helper reads the same raw scene as the new raw helper.

The native blur uses the live scene rather than the bottom-layer cache. Its radius and levels are independent of `[appearance.blur]`; native brightness, contrast, saturation and noise are not applied to this input. Windows can therefore select glass with native blur disabled. A preset that neither enables nor reads the blurred input allocates no blur buffers. Existing shaders and the original `umbriel_sample` behaviour are unchanged.

With `include_title_bar = true`, `uv` and `umbriel_size` describe the combined title-bar/client rectangle. Its outer perimeter has one bevel; the internal join has none. A one-logical-pixel separator uses 10% white when focused and 6% when unfocused. The title bar must be enabled and translucent, with its background alpha at least `blur_ignore_alpha`. Opaque bars, hidden bars and presets that leave this setting disabled retain the existing behavior.

Blur support participates in visibility, damage and animation captures. Finished material still uses the existing window corners, alpha threshold, clipping and capture policy. Preset reloads, shader errors and render failures follow the existing effect handling. The demonstration material preserves premultiplied alpha; client text is drawn afterwards. It currently assumes radius-10 corners, so adjust its radius constant if your window rule differs.

### Liquid glass

Include `backdrop/liquid-glass/effect.toml` and select `backdrop_effect = "liquid-glass"` in a window or [layer rule](layer-rules.md#backdrop-shaders). The preset bends the live scene at the edges of translucent surfaces. For a frosted lens, set `blur_radius = 5` in its `backdrop_input` table. The default of zero keeps the image sharp. Both modes support a shared title bar.

To tune the lens, copy the preset and its `shader.glsl` to your configuration directory and include the local copy. These are the defaults in the preset.

```toml
[effects.preset.liquid-glass.glass]
refraction = 24
bezel = 24
dispersion = 0.1
highlight = 0.5
outline = 0.5
tint = "#FFFFFF0F"
```

| Key          | Range       | Effect                                                                                                                           |
| ------------ | ----------- | -------------------------------------------------------------------------------------------------------------------------------- |
| `refraction` | −128 to 128 | Displacement in logical pixels at the edge. Positive values sample toward the center and negative values sample beyond the edge. |
| `bezel`      | 1 to 256    | Width of the curved edge in logical pixels. On narrow surfaces the width and displacement scale down together.                   |
| `dispersion` | 0 to 1      | Separate the red and blue samples. Set to zero for no color fringe.                                                              |
| `highlight`  | 0 to 1      | Strength of directional light on the rim.                                                                                        |
| `outline`    | 0 to 1      | Strength of a uniform line one logical pixel wide.                                                                               |
| `tint`       | color       | Color over the sampled scene. Alpha controls its strength.                                                                       |

The `glass` table reserves enough sampling padding for the largest displacement including dispersion. Larger displacements can increase the area repainted when the scene changes. A larger explicit `backdrop_input.padding` is preserved.

Custom backdrop shaders can declare `uniform vec4 umbriel_glass[3]`. The first vector holds refraction, bezel, dispersion and highlight. The second vector's first component holds outline and the third vector holds the unpremultiplied tint. Without a `glass` table these values are zero. The bundled shader also reads `umbriel_corner_radius` (top left, top right, bottom right, bottom left) and the layer region arrays declared in its source. All distances use logical pixels.

The lens, outline and layer shape recovery are adapted from [umbriel-glass by trivisa-itihasa](https://github.com/trivisa-itihasa/umbriel-glass/tree/7d3983f82752e84a9e8e2fc8819dd49712f90acd), patches 0001–0004, under the MIT license.

### What a window effect sees

The drawing order is **desktop → glass/native blur → window shader → border-linked overlay → client surfaces**. `umbriel_sample` reads the current target before any client content is drawn. It therefore cannot sample or recolor the client's text and images. A border's `overlay` reads the result of the window shader and also stays beneath the client. Output-wide `screen` shaders still run after the windows and can apply text or color enhancements to the completed scene.

At rest the input includes the desktop and any glass/native blur already drawn below the client. Inside an enclosing animation capture (opening, closing, moving, workspace switches, overview, or drag physics), the input also includes the scene beneath that capture. Isolated window captures exclude the desktop and can supply a transparent input; generated materials must return premultiplied RGBA. Window feedback history contains the material result before client content.

### Reload and failures

Referenced presets compile at startup, on effects reload, and during runtime action preparation. A compile error is logged with the preset's name and the driver's message, whose line numbers count from the top of the shader file; that preset renders plainly (opening and closing animations keep their built-in animation, `style` and `scale` included) until a reload fixes it. Unknown names, or a preset of the wrong kind for a selector, report a diagnostic and are dropped: a top-level `[effects]` selector selects nothing, and a window rule's or output's own override falls back to an earlier matching rule or the `[effects]` default. Shaders are trusted local GPU code; keep them small and side-effect free.

## Cost

Unreferenced presets and pools add no rendering work. Named keybinds and enabled hot corners prepare programs before use; selections retain bookkeeping state. A border effect renders the ring through a capture and one program pass per frame on each window it draws: the focused window, and eligible unfocused windows allowed by the global setting or a window rule. It requests extra frames only while its program reads `umbriel_time` and its clock advances, capped by `max_fps`. Light adds a second program pass and a blurred pyramid where the ring draws, and a blend on every output its light reaches. A window effect copies the pixels under the window and runs one pass per window per frame. Screen and cursor effects each run one pass over the output or the radius square and disable direct scanout on that output. Drag physics costs only while a window is held or settling. With `in_capture = false`, a pending screencopy or image-copy capture of an output composes its frame twice whenever any window, screen, or cursor effect is visible on that output.
