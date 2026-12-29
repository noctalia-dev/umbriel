# Animation

Animation settings live under `[animation]`. The top-level values provide defaults, and each event can override them.

```toml
[animation]
enabled = true
duration_ms = 250
curve = "easeout"

[animation.windows_in]
enabled = true
curve = "spring:1,900"
style = "popin"
scale = 0.5

[animation.windows_out]
enabled = true
curve = "spring:1,1400"
style = "popin"
scale = 0.8

[animation.windows_move]
enabled = true
curve = "spring:1,800"

[animation.windows_resize]
enabled = true
curve = "spring:1,900"

[animation.windows_opacity]
enabled = true
curve = "spring:1,900"

[animation.workspaces]
style = "slide"
enabled = true
curve = "spring:1,800"

[animation.overview]
enabled = true
curve = "spring:1,800"
workspace_curve = "spring:1,1000"

[animation.scratchpad]
enabled = true
curve = "spring:1,800"
dim = 0.8
blur = false
blur_strength = 1.0

[animation.dialogs]
enabled = true
dim = 0.3

[animation.border]
enabled = true
curve = "spring:1,900"

[animation.dim_unfocused]
enabled = true
dim = 0.0

[animation.layers]
enabled = false
```

## Defaults

| Key           | Default     | Description                             |
| ------------- | ----------- | --------------------------------------- |
| `enabled`     | `true`      | Master switch for every transition.     |
| `duration_ms` | `250`       | Default duration for non-spring curves. |
| `curve`       | `"easeout"` | Default easing curve.                   |

Each event other than `windows_drag` also accepts `enabled`, `duration_ms`, and `curve`. A spring curve chooses its own duration, so `duration_ms` has no effect on that event.

## Event tables

| Table                          | Additional fields                                                   | Transition                                                                     |
| ------------------------------ | ------------------------------------------------------------------- | ------------------------------------------------------------------------------ |
| `[animation.windows_in]`       | `style`, `scale`                                                    | Window opening                                                                 |
| `[animation.windows_out]`      | `style`, `scale`                                                    | Window closing                                                                 |
| `[animation.windows_minimize]` | `scale`, and no `effect`                                            | Floating window minimizing and restoring                                       |
| `[animation.windows_move]`     | none                                                                | Position during moves, reflow, maximize, and restore                           |
| `[animation.windows_resize]`   | none, and no `effect`                                               | Size during the same changes                                                   |
| `[animation.windows_opacity]`  | none, and no `effect`                                               | Window opacity changes, and backdrop blur on focus changes                     |
| `[animation.workspaces]`       | `style`                                                             | Workspace switching                                                            |
| `[animation.overview]`         | `workspace_curve`                                                   | Overview opening, closing, and filmstrip movement                              |
| `[animation.scratchpad]`       | `dim`, `blur`, `blur_strength`                                      | Scratchpad show and hide, a window leaving for its workspace, and its backdrop |
| `[animation.dialogs]`          | `dim`, and no `effect`                                              | Shade over a window while a modal dialog is attached to it                     |
| `[animation.border]`           | none                                                                | Focus-border color                                                             |
| `[animation.dim_unfocused]`    | `dim`                                                               | Unfocused window dimming                                                       |
| `[animation.layers]`           | none                                                                | Layer-shell map and unmap                                                      |
| `[animation.windows_drag]`     | `physics` (default `false`) plus the drag-physics tuning keys below | Drag physics                                                                   |

`windows_minimize` fades a minimizing floating window out while it shrinks to `scale` toward the bottom center of its output's usable area; `scale = 1.0` fades without shrinking. A dock or taskbar on the same output can tell Umbriel where a window's icon is (`set_rectangle` in `zwlr_foreign_toplevel_handle_v1`); the window then shrinks into the icon instead, and `scale` only matters when it is `1.0`. A restore plays the same timeline back from wherever the window is drawn. The window's state changes at once: it reports `minimized` and takes no input while it is still fading.

`windows_in` accepts `popin`, `zoom`, `slide`, `fade`, or `none`. `windows_out` accepts `fade`, `slide`, `popin`, or `zoom`. `workspaces` accepts `slide` or `reveal` (see [Workspace reveal](#workspace-reveal)). `scale` applies to `popin`: an opening window grows from it to full size, and a closing window shrinks toward it, while both fade.

`windows_move` moves a window while `windows_resize` changes its size, so a slow move can still resize quickly. While the size animates, the window's latest frame is stretched to fit. With `windows_resize` disabled, the size changes at once while the window still moves. When the two timelines differ, a window can briefly overlap its neighbours during a reflow. Borders and shadows follow the layout's size even when the application has not redrawn yet. A tiled window that settles smaller than its tile, such as a terminal sized to whole character cells or a browser popup that sizes itself, keeps its own size and is centered in the tile, leaving a transparent margin inside its border.

A client needs a few frames to redraw at a new size, so a layout change that resizes windows waits for it. The screen keeps showing every window as it was, with a newly opened window not yet visible, until each resized window has redrawn, at its new size or at a nearby size it picks itself, as terminals that size to whole character cells do. A newly opened window whose first frame does not fit its tile stays hidden the same way until it has answered its tile's size. The windows then move and resize from where they were, or, with `windows_move` disabled, appear in their final place and size in the same frame. A slow or unresponsive client is waited for at most 150 ms; a window that never redraws is shown at the size it last drew, never stretched to its tile. A window that is still resizing when another resize arrives, such as from a held resize key, continues from where it is instead of waiting again. Resizing a tile with the mouse does not wait: the tile follows the pointer and shows the window's frame as the application drew it.

When a tiled window closes while `windows_out` is disabled, its last frame stays on screen until the windows filling its space have redrawn, so the wallpaper never shows there.

`animation.overview.workspace_curve` controls filmstrip movement after wheel, keyboard, and touchpad navigation. A released touchpad gesture keeps the speed the fingers had when its curve is a spring: `[animation.workspaces]` for the workspace switch, `[animation.overview]` for the overview and spread open and close, and `workspace_curve` for the filmstrip. Any other curve starts from rest.

Scratchpad `dim` and `blur` remain active without a fade when animation is disabled. `dim` is the opacity of the black layer over the output behind a visible scratchpad; `blur` blurs it when `[appearance.blur]` is enabled, and `blur_strength` scales that blur from 0.0 (none) to 1.0 (the full `[appearance.blur]` strength).

A window leaving a scratchpad for a workspace fades in there over the same curve that hid it, starting transparent even when the pad was on screen. A move to a workspace that is not active, and a restore that an output loss or a removed `[[scratchpad]]` performs, show the window at full opacity instead.

Dialogs `dim` works the same way: it is the opacity, 0.0 to 1.0 and `0.3` by default, of the black shade over a window while a modal dialog is attached to it (see [Dialogs](window-states.md#dialogs)). The shade fades in when the dialog attaches and out when it leaves, and stays without a fade when animation is disabled.

## Window opacity

`[animation.windows_opacity]` fades between the opacity and window and title-bar blur defined by window rules when focus changes, and fades opacity set by `window-set-opacity` and `window-modify-opacity`. It is enabled by default and uses the same default timing as `[animation.border]`: `curve = "spring:1,900"`, with a 250 ms fallback for duration-based curves. Explicit top-level `[animation] duration_ms` and `curve` values supply defaults just as they do for the other event tables. Each table can override them independently.

Use `enabled = false` for immediate changes. With a non-spring curve, `duration_ms` sets the fade length. A spring derives its own duration. Refocusing during a fade starts from the current appearance. Border colors keep using `[animation.border]`; disabling that table does not disable opacity or blur fades. `[animation.dim_unfocused]` darkens unfocused windows independently of window rules; see [Unfocused dimming](#unfocused-dimming).

```toml
[animation.windows_opacity]
enabled = true
duration_ms = 200
curve = "easeinoutcubic"
```

## Unfocused dimming

```toml
[animation.dim_unfocused]
dim = 0.3
```

`[animation.dim_unfocused]` `dim`, 0.0 to 1.0 (`0.0` by default), is the opacity of a black shade over each unfocused window, like the shade dialogs `dim` draws. The window gets darker without turning transparent, so nothing behind it shows through and backdrop blur does not turn on. Borders, the title bar, popups, and an attached dialog stay undimmed. The shade fades when focus changes, and stays without a fade when the table or animation is disabled. The workspace and spread overviews shade every window card, and every window in the spread overview's workspace miniatures, except the selected window, whose card carries the focused border. That shade follows the selection without a fade. For translucent unfocused windows, set window-rule `opacity` with `match.is_focused = false` instead (see [Fade unfocused windows](window-rules-appearance.md#fade-unfocused-windows)).

## Curves

Use a built-in curve such as `linear`, `ease`, `easeout`, `snappy`, `bounce`, or `elastic`; a cubic Bézier string; or a spring:

```toml
curve = "0.05,0.9,0.1,1.0"
# Or use a spring:
# curve = "spring:1,1000"
```

For Bézier curves, x coordinates must be between 0 and 1. Spring syntax is `spring:<damping>,<stiffness>`:

- Damping below 1 overshoots.
- Damping 1 reaches the target without overshoot.
- Damping above 1 approaches more slowly.
- Greater stiffness settles faster.

Register reusable names when several events share a curve:

```toml
[animation.beziers]
myBezier = [0.05, 0.9, 0.1, 1.05]

[animation.springs]
myBounce = { damping = 0.5, stiffness = 200 }
```

Then set `curve = "myBezier"` or `curve = "myBounce"`.

## Custom effects

Every animation event other than `windows_drag` can run a custom program. Define an `animation` preset and select it with `effect`; the event's enabled state, duration, and curve still control its timeline. Umbriel ships `reveal` and `squash`:

```toml
[include]
files = [
  "/usr/share/umbriel/effects/animation/reveal/effect.toml",
  "/usr/share/umbriel/effects/animation/squash/effect.toml",
]

[animation.windows_in]
duration_ms = 300
curve = "easeout"
effect = "reveal"

[animation.windows_out]
duration_ms = 250
curve = "easeout"
effect = "reveal"

[animation.windows_move]
effect = "squash"
```

Adjust `/usr` for the package prefix. Defining your own preset, the shader interface, and reload behavior are in [Effects](effects.md). `windows_in` and `windows_out` without an effect keep their built-in fade and `style`; with an effect selected, `style` and `scale` are ignored. A running event keeps its program; a reload affects the next event.

### Animation uniforms

| Name                       | Meaning                                       |
| -------------------------- | --------------------------------------------- |
| `umbriel_progress`         | Eased progress, including overshoot           |
| `umbriel_clamped_progress` | Eased progress clamped to 0 through 1         |
| `umbriel_linear_progress`  | Progress before easing                        |
| `umbriel_direction`        | `1` for entering and `-1` for leaving         |
| `umbriel_random_seed`      | Four stable random values for this transition |

### Targets

`windows_in`, `windows_out`, `windows_move`, and `dim_unfocused` process the window and its subsurfaces as one target; `border` processes the ring alone. `scratchpad` covers the window's show and hide fade, the fade of a window leaving the pad for its workspace, and the dim and blur backdrops. `layers` covers a layer-shell surface's own tree. `workspaces` and `overview` process whole workspace or overview trees, so they see the results of inner effects. Effects composite descendants before ancestors.

## Drag physics

```toml
[animation.windows_drag]
physics = true
on_moves = false
on_resize = false
stiffness = 36.0
damping = 6.5
coupling = 100.0
pointer_response = 2.0
max_displacement_px = 200.0
settle_after_pause_s = 0.25
```

With drag physics on, a window dragged with the pointer bends like an elastic sheet pinned under the pointer, trails its motion, and settles when released or held still. It needs the animation master switch. With `on_moves = true` the same sheet follows the layout's own moves (a reflow, a change of gap or outer margin, a workspace change), pinned at the window's centre and dragged by the move, so the window trails behind its slot and settles where it lands. A move with no travel to follow, such as a window placed somewhere in one frame because `windows_move` is disabled, leaves the window rigid. `on_resize = true` gives the sheet to a change of size instead: each edge pulls its own way, so a tile growing over a column change or a window resized by hand bends as it settles. Both are separate switches, so a desktop can have the spring on the moves alone, on the resizes alone, or on both. Border, window, and overlay effects keep rendering on the deformed window. A window closed mid-drag keeps its shape while it fades.

The tuning keys shape the sheet; out-of-range values are clamped to their range with a logged diagnostic, and they apply from the next drag on.

| Key                    | Default | Range          | Effect                                                                                                          |
| ---------------------- | ------- | -------------- | --------------------------------------------------------------------------------------------------------------- |
| `stiffness`            | 36.0    | 1.0 to 10000.0 | How strongly each point of the sheet returns to rest.                                                           |
| `damping`              | 6.5     | 1.0 to 100.0   | How fast the wobble decays; low values keep the sheet springy.                                                  |
| `coupling`             | 100.0   | 0.0 to 10000.0 | Rigidity between neighbouring points; low values make the sheet jelly-like.                                     |
| `pointer_response`     | 2.0     | 0.0 to 10.0    | How far a pointer motion loads the sheet; 0 keeps the window rigid.                                             |
| `max_displacement_px`  | 200.0   | 1.0 to 4000.0  | Excursion cap in logical pixels.                                                                                |
| `settle_after_pause_s` | 0.25    | 0.1 to 5.0     | Rendering pause after which the sheet snaps back to rest. Ordinary frames never trigger it at any refresh rate. |
| `on_moves`             | `false` | bool           | Deform the window on the layout's own moves too, not only while the pointer drags it.                           |
| `on_resize`            | `false` | bool           | Deform the window as it is resized, each edge pulling outward (or inward).                                      |

Only the window's own content deforms; its drop shadow follows that deformation within the window's shadow bounds. Re-grabbing a window while it settles continues its motion. Under the default `popin` style, or under `zoom`, the closing snapshot's clip grows by the deformation margin, so a client-side decoration extending past the window's geometry can remain visible within that margin while the snapshot fades.

## Workspace reveal

`animation.workspaces.style` accepts `"slide"` (the default) or `"reveal"`. Reveal keeps both workspaces at their resting positions while an animation shader combines two full-output scenes, including wallpaper, windows, decorations and shell surfaces. Application content stays live, including during workspace swipes. Native navigation still controls focus, direction and settling.

Include the bundled preset alongside your existing includes, then select it:

```toml
[include]
files = ["/usr/share/umbriel/effects/animation/workspace_wipe/effect.toml"]

[animation.workspaces]
style = "reveal"
effect = "workspace_wipe"
enabled = true
duration_ms = 300
curve = "easeout"
```

Use your installation prefix in the include path. Reveal requires an animation preset with a shader; a missing or invalid selection produces a configuration diagnostic and uses slide. Shader compilation failures are reported by the effect registry. If reveal composition fails, navigation resumes native slide at the current progress. Disabling workspace animation ends the transition. `effects.in_capture` continues to control persistent window/screen effects in captures; the workspace transition itself remains visible.

Reveal shaders use `umbriel_sample(uv)` for the outgoing scene and `umbriel_sample_incoming(uv)` for the incoming scene, with output-wide UVs. The shader returns the final scene pixel; for example, `mix(umbriel_sample(uv), umbriel_sample_incoming(uv), umbriel_clamped_progress)` produces a crossfade. A shader that reads only `umbriel_sample` shows only the outgoing scene. `umbriel_sample_previous` reads this effect's previous result.
