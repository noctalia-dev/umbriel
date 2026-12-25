# Layer Rules

Layer rules apply visual effects and capture protection to layer-shell surfaces such as bars, launchers, and notifications. Run `umbriel layers` to list active namespaces.

```toml
[[layer_rule]]
match.namespace = "^noctalia-bar-"
blur = true
blur_ignore_alpha = 0.5
blur_popups = true
```

## Matching

| Selector           | Type  | Description                                                |
| ------------------ | ----- | ---------------------------------------------------------- |
| `match.namespace`  | regex | Match the layer surface namespace.                         |
| `match.layer`      | enum  | Match `"background"`, `"bottom"`, `"top"`, or `"overlay"`. |
| `match.at_startup` | bool  | Match during or after the first 60 seconds.                |

Regular expressions match any part of a namespace. Use `^` and `$` for an exact match. The selector takes either one pattern or an array of them, and any one of them matching is enough.

Selectors are optional: a rule without them matches every layer surface, and every matching rule contributes its values.

## Effects

| Key                 | Type   | Description                                                                                                               |
| ------------------- | ------ | ------------------------------------------------------------------------------------------------------------------------- |
| `dim_behind`        | float  | Darken content below this layer on its output; `0.0`–`1.0`, default `0.0`.                                                |
| `backdrop_effect`   | string | Select a backdrop preset or use `"off"` to return to native blur settings.                                                |
| `corner_radius`     | int    | Round the blur or backdrop when the client supplies no blur region. Range 0–1000 logical pixels, default 0.               |
| `blur`              | bool   | Enable/disable blur for the layer surface.                                                                                |
| `blur_popups`       | bool   | Enable/disable blur for descendant XDG popups.                                                                            |
| `blur_ignore_alpha` | float  | Skip blur below an alpha threshold.                                                                                       |
| `blur_optimized`    | bool   | Override the global optimized-blur choice.                                                                                |
| `block_capture`     | bool   | Leave the surface out of screenshots and recordings; see [Hide a layer from screenshots](#hide-a-layer-from-screenshots). |

Layer-shell blur is off by default. Every matching rule contributes its settings, and later values take precedence.

Optimized blur samples the cached wallpaper blur, so a surface that opens over windows shows the wallpaper through it instead of the windows. Set `blur_optimized = false` on such surfaces (panels, docks, notifications) to blur the live content behind them; it costs GPU time on every frame they are visible and something behind them changes. Surfaces that only cover the wallpaper, such as a bar, keep the cheaper optimized blur. Popups, such as a bar's menus and tooltips, always blur the live content behind them, whatever `blur_optimized` says.

## Backdrop shaders

Use any [backdrop preset](effects.md#backdrop-shaders) behind a layer surface. For example, include the bundled [liquid glass](effects.md#liquid-glass) preset and match only the Noctalia surfaces you want to shade.

```toml
[include]
files = ["/usr/share/umbriel/effects/backdrop/liquid-glass/effect.toml"]

[[layer_rule]]
match.namespace = "^noctalia-(bar-.*|notification|dock|panel|attached-panel|osd)$"
backdrop_effect = "liquid-glass"
blur_ignore_alpha = 0.0
```

The preset samples the live scene. Its own blur radius controls frosting. Native `blur` and `blur_optimized` apply again if the preset is disabled or fails to load. Descendant XDG popups keep their separate `blur_popups` policy. Surfaces using the shell material protocol retain their own material.

With `appearance.blur.client_requests` enabled, the compositor clips the effect to the client's blur region. An empty request hides it. Without a request, the whole surface is eligible, so take care with transparent full-screen layers. Keep native blur enabled when the client relies on the advertised blur capability to send a region.

The liquid glass preset estimates rounded corners, flared edges and joins from that region. Up to eight separate shapes get independent lenses, largest first. Extra shapes, sparse frames and regions with more than 512 rectangles get flat tint over the chosen backdrop. The original region still clips every pixel. Each layer surface draws its own rim, so a thin line can remain where a bar meets a panel on another surface.

## Hide a layer from screenshots

```toml
# Keep notifications out of screenshots and recordings
[[layer_rule]]
match.namespace = "^noctalia-notification$"
block_capture = true
```

`block_capture` works as it does for [windows](window-rules-behavior.md#hide-a-window-from-screenshots): output and region captures show what is underneath, the surface stays visible locally, and frames already recorded cannot be recalled. Its subsurfaces, popups, closing fade, and overview copy are left out too.

## Keyboard focus

A layer surface declares its own keyboard interactivity through the layer-shell protocol; no rule overrides it.

| Interactivity | Behavior                                                                             |
| ------------- | ------------------------------------------------------------------------------------ |
| `none`        | Never receives keyboard focus. Clicking the surface leaves the focused window alone. |
| `on_demand`   | Takes focus when mapped; clicking a window or using a focus action moves focus away. |
| `exclusive`   | Keeps keyboard focus; windows receive no keys and focus actions cannot leave it.     |

Launchers and panels with search fields commonly use `on_demand`.

In the interactive overview (open, not already closing), `focus_on_type_in_overview` makes an `on_demand` surface take keyboard focus when the user starts typing, forwarding the triggering key and its modifiers. Only mapped `overlay` and `top` surfaces on the output under the pointer are considered, and the topmost matching surface wins; a surface that already holds the keyboard keeps it.

| Key                         | Type | Description                                                                        |
| --------------------------- | ---- | ---------------------------------------------------------------------------------- |
| `focus_on_type_in_overview` | bool | Focus this `on_demand` layer surface when typing in the overview; default `false`. |

This is intended for launchers with "type to search". Map the surface with keyboard interactivity `none`, switch it to `on_demand`, and commit. The surface then waits unfocused; typing in the overview focuses it and forwards the character. Mapping directly with `on_demand` while the overview is interactive also waits for typing instead of taking focus immediately; outside the interactive overview, `on_demand` still takes focus when it maps. Only the output under the pointer is searched, so move the pointer to the monitor holding the launcher before typing. To release focus back to the overview, set keyboard interactivity to `none`, commit, then set it back to `on_demand` and commit again. Bound keybinds, global shortcuts, overview shortcut-badge keys, overview navigation keys, and a shell's alphanumeric overview search take precedence and do not focus the layer.

```toml
[[layer_rule]]
match.namespace = "^my-launcher$"
focus_on_type_in_overview = true
```

While the overview is interactive, it hides the fullscreen root, so top layers draw above it and can receive input; a matching `top` surface can therefore take focus-on-type even when a fullscreen window covered the output before the overview opened. Once the overview starts closing, the fullscreen coverage policy applies again. While a fullscreen window covers an entire output outside the overview, top-layer surfaces on that output remain underneath it and cannot receive keyboard focus, including with `exclusive` interactivity. While a scratchpad with no fullscreen window is shown over it, top layers draw above both and can receive keyboard input. When fullscreen content scrolls partly or completely off-screen, top layers are drawn above it and can receive keyboard input. Overlay-layer surfaces can still take focus over fullscreen. Once a top-layer surface is uncovered, an `exclusive` one takes keyboard focus back; an `on_demand` one waits to be clicked.

## Dim behind

```toml
[[layer_rule]]
match.namespace = "^vicinae$"
dim_behind = 0.4
```

The dim covers the layer's output, below that layer in the scene stack. The layer, its popups, and surfaces above it retain their normal brightness. It follows the layer's opening fade and clears when the layer unmaps. It does not require keyboard focus and does not intercept pointer input. Several dimming surfaces stack their dimming; set `dim_behind = 0.0` in a later matching rule to disable it.
