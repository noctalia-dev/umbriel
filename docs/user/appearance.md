# Appearance

Configure Umbriel's colors, borders, blur, and shadows. Title bars have their own page, [Title bars](title-bars.md); the tab group bar is under [Tab bar](tab-groups.md#tab-bar); per-application overrides are [Appearance rules](window-rules-appearance.md).

```toml
# Thicker borders and rounder corners
[appearance]
border_width = 3
corner_radius = 14
```

## Colors

```toml
[colors]
background = "#141419FF"
text_primary = "#E8E8EAFF"
text_muted = "#8A8A92FF"
accent_primary = "#7AA3FFFF"
accent_secondary = "#F5C96BFF"
warning = "#F5C96BFF"
error = "#FF6B6BFF"
insert_hint = "#7FC8FF80"
backdrop = "#000000FF"
shadow = "#0000007F"
```

Colors use `#RRGGBB` or `#RRGGBBAA`.

| Key                | Description                                                             |
| ------------------ | ----------------------------------------------------------------------- |
| `background`       | Background for Umbriel panels and banners.                              |
| `text_primary`     | Primary text.                                                           |
| `text_muted`       | Secondary help and status text.                                         |
| `accent_primary`   | Titles, key chords, and primary emphasis.                               |
| `accent_secondary` | Secondary emphasis and group headings.                                  |
| `warning`          | Warning text and borders.                                               |
| `error`            | Error text and confirmation borders.                                    |
| `insert_hint`      | Drop-target preview during dragging.                                    |
| `backdrop`         | Fullscreen background and RGB color of the opaque emergency lock blank. |
| `shadow`           | Window and shell shadow color and opacity.                              |

### Border colors

```toml
[colors.border]
focused = "#7AA3FFFF"
unfocused = "#292933FF"
outer = "#1A1A1FFF"
```

`focused` and `unfocused` color the inner border; `outer` colors the optional outer border. A [window rule](window-rules-appearance.md#borders-that-show-window-state) can override any of them for the windows it matches.

### Overview colors

```toml
[colors.overview]
background_tint = "#10101430"
workspace_background = "#00000044"
badge = "#7AA3FFFF"
# shadow = "#0000007F" # Optional; defaults to colors.shadow.
```

| Key                    | Description                                                                             |
| ---------------------- | --------------------------------------------------------------------------------------- |
| `background_tint`      | Tint over the desktop behind the overview.                                              |
| `workspace_background` | Background behind each workspace preview.                                               |
| `badge`                | Shortcut badge color.                                                                   |
| `shadow`               | Shadow color for workspace previews and spread thumbnails; defaults to `colors.shadow`. |

See [Workspace overview](workspaces-overview.md#settings-and-behavior) and [Spread overview](spread-overview.md) for overview behavior.

## Windows

```toml
[appearance]
prefer_no_csd = true
border_width = 2
outer_border_width = 0
corner_radius = 12
corner_shape = "smooth"
drag_opacity = 0.75
opaque_fullscreen = true
```

| Key                  | Default    | Description                                                                                                                            |
| -------------------- | ---------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| `prefer_no_csd`      | `true`     | Ask applications to leave decorations to Umbriel. The [title bar](title-bars.md) is set separately.                                    |
| `border_width`       | `2`        | Inner border width in logical pixels.                                                                                                  |
| `outer_border_width` | `0`        | Outer ring width in logical pixels.                                                                                                    |
| `corner_radius`      | `12`       | Radius of the whole decorated window; `0` keeps it square.                                                                             |
| `corner_shape`       | `"smooth"` | `"smooth"` corners ease out of the straight edges; `"circular"` uses plain circular arcs. Full-radius corners stay circles either way. |
| `drag_opacity`       | `0.75`     | Opacity while dragging a window.                                                                                                       |
| `opaque_fullscreen`  | `true`     | Draw fullscreen windows over the backdrop and ignore window rule `opacity`.                                                            |

- Borders draw outside the window content and count in layout spacing.
- A [window rule](window-rules-appearance.md#borders-corners-and-shadow) can override the border widths and corner radius for matching windows.
- With `opaque_fullscreen = false`, a translucent fullscreen window shows the desktop behind it and can be blurred.

> [!NOTE]
> Restart applications after changing `prefer_no_csd`; they read it when they connect.

## Blur

```toml
[appearance.blur]
enabled = true
client_requests = true
optimized = true
passes = 2
radius = 5
noise = 0.02
brightness = 0.9
contrast = 0.9
saturation = 1.1
```

| Key                 | Default | Description                                                              |
| ------------------- | ------- | ------------------------------------------------------------------------ |
| `enabled`           | `true`  | Enable blur rendering.                                                   |
| `client_requests`   | `true`  | Default for honoring client blur requests; window rules can override it. |
| `optimized`         | `true`  | Share one cached background blur across surfaces on an output.           |
| `include_title_bar` | `false` | Combine eligible live native title-bar/client blur.                      |
| `passes`            | `2`     | Blur passes from 0 to 8.                                                 |
| `radius`            | `5`     | Blur radius from 0 to 100.                                               |
| `noise`             | `0.02`  | Noise overlay from 0.0 to 1.0.                                           |
| `brightness`        | `0.9`   | Brightness multiplier from 0.0 to 2.0.                                   |
| `contrast`          | `0.9`   | Contrast multiplier from 0.0 to 2.0.                                     |
| `saturation`        | `1.1`   | Saturation multiplier from 0.0 to 2.0.                                   |

- `enabled` is the master switch. Use a [window rule](window-rules-appearance.md) or [layer rule](layer-rules.md) to enable blur for surfaces that do not request it.
- Applications can also ask for blur themselves through `ext_background_effect_v1`: the application decides which part of its surface is blurred, even without a rule, and can turn blur off even under a rule. Set `client_requests = false` to ignore these requests by default, or use a window rule's [`blur_client_requests`](window-rules-appearance.md#client-blur-requests) for individual windows and their popups. `enabled = false` disables all blur, including requests allowed by a rule.
- Shell surfaces can request blur behind their visible pixels without a layer rule. Transparent gaps between items stay clear. Both `enabled` and `client_requests` must be on.
- Optimized blur samples the wallpaper. Set `optimized = false` to blur the live windows behind a surface, at a higher rendering cost.
- `include_title_bar = true` shares one native blur operation across a translucent server title bar and its client. The `[appearance.blur]` settings still apply, and no separator is drawn. It requires live blur (global `optimized = false` or a window's `blur_optimized = false`) and a window blur rule. With cached blur, a client-requested blur region, or a title bar that is opaque or below `blur_ignore_alpha`, the title bar and client are blurred separately. Closing windows also blur their title bar separately.
- Apps that clear their content before closing can leave a blurred rectangle; see [Transparent content and blur](window-rules-appearance.md#transparent-content-and-blur).

### GTK 4 applications

Some GTK 4 applications create a background-effect object even when their content does not request blur. Its empty blur region asks Umbriel to leave the background unblurred, including when a matching window rule sets `blur = true`.

To let Umbriel's rules control blur for one application and its popups, set `blur_client_requests = false` on a matching rule:

```toml
[[window_rule]]
match.app_id = '^org\.gnome\.Nautilus$'
blur = true
blur_client_requests = false
```

The rule takes effect on config reload, including for open windows. The window still needs transparency for the blur to show.

To ignore client requests by default for all applications:

```toml
[appearance.blur]
enabled = true
client_requests = false
```

Keep `blur = true` on matching window rules. Applications that need to request their own blur can opt back in with `blur_client_requests = true`, even under this disabled default.

To prevent a GTK application from using the protocol at all, launch it with GTK's [`GDK_WAYLAND_DISABLE`](https://docs.gtk.org/gtk4/running.html#GDK_WAYLAND_DISABLE) environment variable, replacing `your-app` with its command:

```sh
GDK_WAYLAND_DISABLE=ext_background_effect_manager_v1 your-app
```

Fully quit the application before relaunching it so the new process reads the variable. The environment variable is an alternative to ignoring client requests through Umbriel's configuration; it is not needed with `blur_client_requests = false`.

## Shadow

```toml
[appearance.shadow]
enabled = true
softness = 10
offset_x = 2
offset_y = 2
```

| Key        | Default | Description                         |
| ---------- | ------- | ----------------------------------- |
| `enabled`  | `true`  | Draw window and shell shadows.      |
| `softness` | `10`    | Blur softness from 0 to 200.        |
| `offset_x` | `2`     | Horizontal offset from -200 to 200. |
| `offset_y` | `2`     | Vertical offset from -200 to 200.   |

- Bars, panels, and popups that request a shadow use the same settings and `colors.shadow` as windows. Setting `enabled = false` hides their shadows even if the shell requests them.
- A window's shadow falls on overlapping floating, pinned, and scratchpad windows below it. Tiled windows never shadow each other.
- Fullscreen windows have no shadow.
- A [window rule](window-rules-appearance.md#borders-corners-and-shadow) can turn the shadow on or off for matching windows.
