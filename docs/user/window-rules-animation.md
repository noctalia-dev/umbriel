# Animation rules

Animation keys override `[animation]` for the windows a rule matches. They change only the matched window's own events; the workspace timeline and other windows keep the global timing. They update while the window is open and on config reload.

```toml
# Slide lone windows in instead of fading, and give floating windows a quick fade.
[[window_rule]]
match.is_alone = true
animation.windows_in.style = "slide"

[[window_rule]]
match.is_floating = true
animation.windows_in.style = "fade"
animation.windows_in.curve = "easeout"
animation.windows_in.duration_ms = 150
animation.windows_out.enabled = false
```

`match.is_alone` follows a window alone in its workspace's tiled layout, so a single tile can move differently from a crowded one, and `match.is_floating` follows floating windows, so a utility panel can open its own way. An unset key falls back to `[animation]`, the `[animation].enabled` master switch still gates every animation, and a rule can enable an animation that is disabled globally for every other window.

A spring curve sets its own length, so `duration_ms` has no effect while the event's curve is a spring, as most of the defaults are. Set `curve` in the same rule to use a duration.

## Animation keys

### Window events

| Key                                | Default | Description                                                                                               |
| ---------------------------------- | ------- | --------------------------------------------------------------------------------------------------------- |
| `animation.windows_in.enabled`     | global  | Open animation on or off.                                                                                 |
| `animation.windows_in.duration_ms` | global  | Open duration, 1 to 10000.                                                                                |
| `animation.windows_in.curve`       | global  | Open curve: a built-in easing, a `[animation.beziers]` or `[animation.springs]` name, or an inline curve. |
| `animation.windows_in.style`       | global  | `"popin"`, `"zoom"`, `"slide"`, `"fade"`, or `"none"`.                                                    |
| `animation.windows_in.scale`       | global  | Start scale for `popin`, 0.1 to 1.0.                                                                      |
| `animation.windows_out.*`          | global  | Close animation, with the same keys and `"fade"`, `"slide"`, `"popin"`, or `"zoom"`.                      |
| `animation.windows_move.*`         | global  | Move animation: `enabled`, `duration_ms`, `curve`.                                                        |
| `animation.windows_resize.*`       | global  | Resize animation: `enabled`, `duration_ms`, `curve`.                                                      |
| `animation.windows_opacity.*`      | global  | Opacity animation: `enabled`, `duration_ms`, `curve`.                                                     |
| `animation.border.*`               | global  | Border color animation: `enabled`, `duration_ms`, `curve`.                                                |
| `animation.dim_unfocused.*`        | global  | Dim unfocused windows: `enabled`, `duration_ms`, `curve`, `dim`.                                          |

`animation.windows_out` takes `style` and `scale` just like `windows_in`, so a window can open with `popin` and close with `fade`.

### Effects

| Key                              | Default | Description                                                                                         |
| -------------------------------- | ------- | --------------------------------------------------------------------------------------------------- |
| `animation.windows_in.effect`    | global  | Replace the open animation with an `[effects.preset.*]` shader, or `""` to clear the global effect. |
| `animation.windows_out.effect`   | global  | The same for the close animation.                                                                   |
| `animation.windows_move.effect`  | global  | The same for the move animation.                                                                    |
| `animation.border.effect`        | global  | The same for the border color animation.                                                            |
| `animation.dim_unfocused.effect` | global  | The same for the dim unfocused animation.                                                           |

An effect preset receives the same uniforms it would from `[animation]`'s `effect` key; see [Custom effects](animation.md#custom-effects).

> [!NOTE]
> A rule affects only the matched window's own transitions. Workspace switching, reflow, and every other window keep the global `[animation]` timing, so two applications can animate differently side by side.
