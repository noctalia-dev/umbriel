# Appearance rules

Appearance keys override the global look for the windows a rule matches. They update while the window is open and on config reload.

```toml
# Blur every window
[[window_rule]]
blur = true
```

## Appearance keys

### Transparency and blur

| Key                    | Default | Description                                                                                            |
| ---------------------- | ------- | ------------------------------------------------------------------------------------------------------ |
| `opacity`              | `1.0`   | Surface opacity, 0.0 to 1.0.                                                                           |
| `blur`                 | off     | Blur behind the window, including a translucent Umbriel title bar.                                     |
| `blur_popups`          | off     | Also blur the window's popups. Popups always blur the live content behind them.                        |
| `blur_client_requests` | global  | Honor client blur requests for the window and its popups; overrides `appearance.blur.client_requests`. |
| `blur_ignore_alpha`    | `0.4`   | Skip blur where the content is more transparent than this, 0.0 to 1.0.                                 |
| `blur_optimized`       | global  | Override `appearance.blur.optimized`.                                                                  |
| `dim_behind`           | `0.0`   | Darken what is below the window on its output, 0.0 to 1.0. See [Dim behind](#dim-behind).              |

### Client blur requests

`blur_client_requests` decides whether an application controls blur through `ext_background_effect_v1`. When `true`, a non-empty client region enables blur for that surface without a `blur` or `blur_popups` rule, and an empty region disables it even under a rule. When `false`, the application's requests are ignored and `blur` and `blur_popups` control their respective surfaces.

An unset value inherits `[appearance.blur].client_requests`. Later matching rules override earlier ones. The setting follows the window and its popups as rules change or the config is reloaded; it does not hide the protocol from the application.

```toml
# Keep compositor-controlled blur for this application's transparent windows.
[[window_rule]]
match.app_id = '^org\.gnome\.Nautilus$'
blur = true
blur_client_requests = false
```

A rule can also set `blur_client_requests = true` when the global default is `false`. The protocol advertises blur whenever the global default or any window rule allows client requests, so applications can still request it. `[appearance.blur].enabled = false` remains the master switch.

### Borders, corners, and shadow

| Key                              | Default | Description                                                                                                                     |
| -------------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `border_width`                   | global  | Override `appearance.border_width`, 0 to 100.                                                                                   |
| `outer_border_width`             | global  | Override `appearance.outer_border_width`, 0 to 100.                                                                             |
| `border_color_focused`           | global  | Override `colors.border.focused`.                                                                                               |
| `border_color_unfocused`         | global  | Override `colors.border.unfocused`.                                                                                             |
| `border_color_outer`             | global  | Override `colors.border.outer`.                                                                                                 |
| `corner_radius`                  | global  | Override `appearance.corner_radius`, 0 to 100.                                                                                  |
| `shadow`                         | global  | Override `appearance.shadow.enabled`.                                                                                           |
| `title_bar`                      | global  | `"on"`, `"negotiated"`, `"forced"`, or `"off"`; overrides `appearance.title_bar.mode`.                                          |
| `title_bar_buttons`              | global  | Override `appearance.title_bar.buttons`: any of `"minimize"`, `"maximize"`, `"close"` from the title outward, or `[]` for none. |
| `title_bar_height`               | global  | Override `appearance.title_bar.height`, 16 to 128.                                                                              |
| `title_bar_font`                 | global  | Override `appearance.title_bar.font`.                                                                                           |
| `title_bar_title_align`          | global  | Override `appearance.title_bar.title_align` (`"left"`, `"center"`, `"right"`).                                                  |
| `title_bar_button_position`      | global  | Override `appearance.title_bar.button_position` (`"left"`, `"right"`).                                                          |
| `title_bar_button_corner_radius` | global  | Override `appearance.title_bar.button_corner_radius`, -1 to 100.                                                                |
| `title_bar_button_size`          | global  | Override `appearance.title_bar.button_size`, -1 to 128.                                                                         |
| `title_bar_button_gap`           | global  | Override `appearance.title_bar.button_gap`, 0 to 100.                                                                           |
| `title_bar_button_padding`       | global  | Override `appearance.title_bar.button_padding`, -1 to 100.                                                                      |
| `title_bar_button_glyph`         | global  | Override `appearance.title_bar.button_glyph` (`"always"`, `"hover"`, `"never"`).                                                |
| `title_bar_button_glyph_size`    | global  | Override `appearance.title_bar.button_glyph_size`, -1 to 128.                                                                   |
| `title_bar_button_glyph_stroke`  | global  | Override `appearance.title_bar.button_glyph_stroke`, -1.0 to 16.0.                                                              |
| `title_bar_button_background`    | global  | Override `appearance.title_bar.button_background`.                                                                              |
| `title_bar_background`           | global  | Override `colors.title_bar.background`.                                                                                         |
| `title_bar_background_unfocused` | global  | Override `colors.title_bar.background_unfocused`.                                                                               |
| `title_bar_text`                 | global  | Override `colors.title_bar.text`.                                                                                               |
| `title_bar_text_unfocused`       | global  | Override `colors.title_bar.text_unfocused`.                                                                                     |
| `title_bar_close`                | global  | Override `colors.title_bar.close`.                                                                                              |
| `title_bar_close_glyph`          | global  | Override `colors.title_bar.close_glyph`.                                                                                        |
| `title_bar_close_glyph_hover`    | global  | Override `colors.title_bar.close_glyph_hover`.                                                                                  |
| `title_bar_maximize`             | global  | Override `colors.title_bar.maximize`.                                                                                           |
| `title_bar_maximize_glyph`       | global  | Override `colors.title_bar.maximize_glyph`.                                                                                     |
| `title_bar_maximize_glyph_hover` | global  | Override `colors.title_bar.maximize_glyph_hover`.                                                                               |
| `title_bar_minimize`             | global  | Override `colors.title_bar.minimize`.                                                                                           |
| `title_bar_minimize_glyph`       | global  | Override `colors.title_bar.minimize_glyph`.                                                                                     |
| `title_bar_minimize_glyph_hover` | global  | Override `colors.title_bar.minimize_glyph_hover`.                                                                               |

### Icon

| Key    | Default     | Description                                                                                                    |
| ------ | ----------- | -------------------------------------------------------------------------------------------------------------- |
| `icon` | application | Icon theme name or image path for the overview and window switcher. See [Application icon](#application-icon). |

### Effects

| Key                       | Default | Description                                                                                                                                                                                            |
| ------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `border_effect`           | global  | Replace `effects.border` with a border preset or pool, or `"off"`.                                                                                                                                     |
| `border_effect_unfocused` | global  | Override `effects.border_unfocused` with `true` or `false`.                                                                                                                                            |
| `window_effect`           | global  | Replace `effects.window` with a window preset or pool, or `"off"`.                                                                                                                                     |
| `backdrop_effect`         | off     | Select a `backdrop` preset behind the client area, translucent Umbriel title bar, and descendant XDG popups, or `"off"` to restore native blur settings. Works with `blur` and `blur_popups` disabled. |

> [!NOTE]
> Fullscreen windows ignore rule `opacity` unless `appearance.opaque_fullscreen = false`. See [Windows](appearance.md#windows).

## Application icon

```toml
# A script that has no icon of its own
[[window_rule]]
match.app_id = "^my-script$"
icon = "~/icons/my-script.png"

# An icon from the icon theme
[[window_rule]]
match.app_id = "^scratchpad-terminal$"
icon = "utilities-terminal"
```

The icon replaces the application's own in the [overview](workspaces-overview.md#application-icons) and window switcher. Paths are absolute or start with `~/`. Rule icons need the optional `umbriel-app-icon` executable on `PATH`.

## Fade unfocused windows

```toml
# Unfocused windows at 85% opacity
[[window_rule]]
match.is_focused = false
opacity = 0.85

[[window_rule]]
match.is_focused = true
opacity = 1.0
```

Opacity and blur fade when focus changes. The fade timing is set in [Window opacity](animation.md#window-opacity). To darken unfocused windows without making them transparent, use [Unfocused dimming](animation.md#unfocused-dimming).

## Borders that show window state

Each `border_color_*` key is independent: an unset one keeps the global color.

```toml
# Amber borders on scratchpad windows
[[window_rule]]
match.is_scratchpad = true
border_color_focused = "#E5C07BFF"
border_color_unfocused = "#5C4A2AFF"
```

`match.is_only_window` holds while no other window is on the workspace:

```toml
# No borders when a window is on its own
[[window_rule]]
match.is_only_window = true
border_width = 0
outer_border_width = 0
```

- Floating windows count; pinned and scratchpad windows do not.
- It does not drive fullscreen or maximize. Those follow `match.is_alone`; see [Rules for a lone window](window-rules-placement.md#rules-for-a-lone-window).

`match.is_cast_target` holds while the window itself is captured:

```toml
# A green frame around the window being shared
[[window_rule]]
match.is_cast_target = true
border_width = 5
border_color_focused = "#40C057FF"
border_color_unfocused = "#40C057FF"
```

- It matches window shares and window screenshots, not whole-output shares.
- The frame is not part of the captured image, so viewers never see it.

## Title bars

```toml
# Title bars only in the stacking layout
[[window_rule]]
match.layout = "stacking"
title_bar = "on"
```

This also covers windows floated by hand in stacking, without adding bars to floating windows in other layouts.

```toml
# Always a bar on the editor, except its Preferences window
[[window_rule]]
match.app_id = "^my-editor$"
title_bar = "forced"

[[window_rule]]
match.app_id = "^my-editor$"
match.title = "^Preferences$"
title_bar = "on"
```

```toml
# Hide the bar while maximized to the edges
[[window_rule]]
match.is_maximized_to_edges = true
title_bar = "off"
```

- A rule overrides the global mode in either direction; an omitted key inherits it.
- Fullscreen and tab groups still hide the bar.
- Forcing a bar does not remove the application's own headerbar.

The modes and the bar's look are described in [Title bars](title-bars.md).

## Applications with their own decorations

```toml
# The app draws its own corners and shadow
[[window_rule]]
match.app_id = "^org[.]gnome[.]TextEditor$"
border_width = 0
corner_radius = 0
shadow = false
```

> [!NOTE]
> Rule border widths do not change layout spacing. A thinner border leaves its gap empty, and a thicker one draws into the gap.

## Transparent content and blur

- `blur_ignore_alpha = 0.01` skips blur under fully or nearly transparent pixels, while still blurring translucent content.
- Some applications clear their content just before closing a window, which can leave a blurred rectangle for a moment. `blur_optimized = false` blurs the live content behind it instead of the wallpaper.
- If a shadow outline remains, add `shadow = false`. This removes the shadow from those windows entirely.

```toml
# Blur only where the app draws something
[[window_rule]]
match.app_id = "^example-app$"
blur = true
blur_ignore_alpha = 0.01
```

## Effects

```toml
# Scanlines on mpv, without the border effect
[[window_rule]]
match.app_id = "^mpv$"
border_effect = "off"
window_effect = "scanlines"
```

Names refer to `[effects.preset.<name>]` or `[effects.pool.<name>]` tables of the matching kind; see [Effects](effects.md#turn-a-default-off-for-one-window-or-output). A window keeps its pick from a pool across rule changes, and runtime overrides take precedence over rules ([Pools](effects.md#pools)).

The `backdrop_effect` key accepts a `backdrop` preset or `"off"`; see [Backdrop shaders](effects.md#backdrop-shaders).

## Dim behind

```toml
# Darken everything behind the launcher
[[window_rule]]
match.app_id = "^launcher$"
dim_behind = 0.5
```

- Content below the window on its output darkens; the window, its popups, and anything above it do not.
- It is suppressed in the overview and does not block pointer input.
- Several dimming windows stack.
- Add `match.is_focused = true` to dim only while the window is focused.
