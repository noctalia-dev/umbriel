# Pointer and focus

Configure how focus follows the mouse, how the cursor behaves, and how windows are moved and resized with the mouse.

```toml
# Focus the window under the pointer
[input.focus]
follows_mouse = "sloppy"
```

## Focus follows mouse

```toml
[input.focus]
follows_mouse = "off"
follows_mouse_max_scroll = 0.5
hover_raises = true
hover_raise_delay_ms = 0
```

| Value      | Behavior                                                                                                             |
| ---------- | -------------------------------------------------------------------------------------------------------------------- |
| `"off"`    | Only clicks, keybinds, activation, and an accepted data drop onto a window move focus.                               |
| `"sloppy"` | Moving onto a window focuses it. Focus given elsewhere, by a keybind or a new window, stays until the pointer moves. |
| `"always"` | Every pointer motion focuses the window under the pointer, including inside the window it is already over.           |

| Key                        | Default | Description                                                                                                                                                           |
| -------------------------- | ------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `follows_mouse`            | `"off"` | One of the values above.                                                                                                                                              |
| `follows_mouse_max_scroll` | unset   | How far, in viewport widths, the layout may scroll to reveal a hovered window. `0.0` allows only fully visible windows. Unset means no limit.                         |
| `hover_raises`             | `true`  | Raise the hovered window above its neighbors. `false` keeps hover to focus only; clicks and keybinds still raise.                                                     |
| `hover_raise_delay_ms`     | `0`     | Milliseconds to stay over a window before raising it, 0 to 10000. Focus still changes immediately. Ignored when hover raising is disabled.                            |
| `refocus_raises`           | `true`  | Raise the refocused window above its neighbors. Applies on workspace/output switch, layer unfocus, or closing a floating window. `false` keeps refocus to focus only. |

- For overlapping floating windows, try `hover_raise_delay_ms = 500` to avoid raising windows as the pointer sweeps across them. Leaving a window cancels its pending raise; clicks and keybinds still raise immediately.
- Scrolling or rearranging the layout under a still pointer never changes focus by itself. With `"always"`, focus moves to the window under a still pointer once the layout settles.
- With `"off"`, the pointer can rest on another monitor than the focused window. Window keybinds (focus, move, resize, fullscreen, move to output) act on the focused window; workspace keybinds act on the monitor under the pointer.
- Dropping files or another payload onto a window focuses it, even with `"off"`. A cancelled or unaccepted drop leaves focus where it was.
- While a dialog has focus, moving over its parent keeps the dialog focused, so the pointer can reach it.
- Open menus, such as a tray menu, stay open while you hover other windows.

## Cursor

```toml
[input.cursor]
theme = ""
size = 24
hardware_cursor = true
follows_focus = false
warp_on_open = false
hide_when_typing = false
hide_timeout_ms = 0
hide_on_touch = true
```

| Key                | Default | Description                                                       |
| ------------------ | ------- | ----------------------------------------------------------------- |
| `theme`            | `""`    | Xcursor theme; empty uses the environment default.                |
| `size`             | `24`    | Cursor size in logical pixels, 1 to 512.                          |
| `hardware_cursor`  | `true`  | Use a hardware cursor plane when available.                       |
| `follows_focus`    | `false` | Move the cursor to the window focused from the keyboard.          |
| `warp_on_open`     | `false` | Move the cursor to a new window that takes focus as it opens.     |
| `hide_when_typing` | `false` | Hide the cursor after a non-modifier key press.                   |
| `hide_timeout_ms`  | `0`     | Hide after this many idle milliseconds, up to 3600000; `0` never. |
| `hide_on_touch`    | `true`  | Hide the cursor while using the touchscreen.                      |

- Set `hardware_cursor = false` if the cursor flickers or disappears.
- A hidden cursor releases hover, so the window under it stops showing hover state until the pointer moves. Games that lock the pointer keep it.
- `follows_focus` moves the cursor to the window's center on keyboard focus changes, keyboard window moves, and activation from the desktop shell. New windows, an application activating one of its open windows, pointer-driven focus, gestures, and the replacement focus after a close do not move it.
- `warp_on_open` moves the cursor to the center of a new window that takes focus as it opens, so a window opened from a launcher on another output brings the pointer along. Windows that open without focus, attached dialogs (focus goes to their parent), and windows opened while a button is held do not move it. Leave it off to keep the pointer on a dock or panel between launches.
- `window-focus-warp <id>` always moves the cursor.

## Move and resize with the mouse

```toml
[input]
client_window_drag = true
window_drag_toggle = "none"
mod_right_double_click = "none"
tiled_edge_resize = false
```

- Mod+drag moves any window. With an Umbriel [title bar](title-bars.md), dragging the bar moves it and a double-click maximizes it.
- Floating windows resize from their edges and corners without a modifier, with or without a title bar.
- Mod+right-drag resizes a window from the nearest edge or corner. Starting in the middle third of both a floating window's width and height resizes it around its center instead, unless it is maximized or fullscreen.
- With `tiled_edge_resize = true`, dragging a tiled window's border, the gap beside it, or the outermost few pixels of the window, resizes it from that edge without a modifier, and the cursor shows the resize arrows there. Double-clicking the gap between two scrolling columns gives each half the screen, side by side; between other windows it gives them equal sizes. In the scrolling layout, double-clicking an outer edge with empty space beyond it stretches the window to the screen edge; a window stretched to the full width counts as maximized, so unmaximizing it brings back its old width. Between two windows each owns its half of the gap; where two gaps cross, the drag resizes both ways. Edges the layout cannot move, such as a dwindle tile's edge at the screen, and a fullscreen or maximized-to-edges window's edges do nothing. The window beside a maximized or fullscreen one owns the whole gap. In the scrolling layout, dragging a maximized window's border or the gap outside it unmaximizes it and resizes it from there; in Dwindle and Master its edges do nothing. In the scrolling layout, shrinking a window from its left or top edge leaves no space there: on release the window slides back to where that edge started. An edge drag grows a window no larger than maximizing it; use the extent actions for a [wide column](window-states.md#wide-columns).
- A floating window dropped mostly off-screen slides back until at least a quarter of it is visible.
- Stacking workspaces snap windows dropped on an edge or corner; see [Drop zones](layout-stacking.md#drop-zones-and-region-placement).

`client_window_drag = false` ignores move requests from applications, such as dragging their own title bar or the empty tab strip of a browser. Resizing from their borders and tearing off tabs still work.

`window_drag_toggle` sets what the other main mouse button does during a window drag:

| Value        | Behavior                                                |
| ------------ | ------------------------------------------------------- |
| `"none"`     | Nothing.                                                |
| `"floating"` | Toggle whether the dropped window is tiled or floating. |
| `"pinned"`   | Toggle whether the dropped window is pinned.            |

The change happens on drop; an impossible change, such as pinning a fullscreen window, is skipped.

`mod_right_double_click` gives a second Mod+right-click on the same window a job:

| Value        | Behavior                                                                                                                            |
| ------------ | ----------------------------------------------------------------------------------------------------------------------------------- |
| `"none"`     | Mod+right-click only resizes.                                                                                                       |
| `"maximize"` | A second click within 300 ms and 8 px toggles maximize, the same way the app's title bar double-click does (see `client_maximize`). |

With `"maximize"`, resizing starts only once the pointer moves more than 8 px. A `Mod+MouseRight` keybind replaces this button entirely.

Bind `window-move-drag` and `window-resize-drag` to drag with another modifier or mouse button as well. They work like Mod+drag and Mod+right-drag, which stay available:

```toml
[keybinds]
"Alt+MouseLeft" = "window-move-drag"
"Alt+MouseRight" = "window-resize-drag"
```

A bound click on a window no longer reaches the application, so pick a modifier your applications do not use with the mouse.

## Drag edge scroll

```toml
[input.drag_edge_scroll]
enabled = true
trigger_zone = 30
delay_ms = 100
max_speed = 1500.0
```

Holding a drag near either end of a scrolling layout scrolls it, so offscreen columns can be reached. This works for file drags, tiled window moves, and overview window cards, which also scroll the workspace rows.

| Key            | Default  | Description                                                 |
| -------------- | -------- | ----------------------------------------------------------- |
| `enabled`      | `true`   | Turn edge scrolling on or off.                              |
| `trigger_zone` | `30`     | Width of the zone at each end in logical pixels, 1 to 1000. |
| `delay_ms`     | `100`    | Time in the zone before scrolling starts, 0 to 10000.       |
| `max_speed`    | `1500.0` | Peak speed in logical pixels per second, 1.0 to 100000.0.   |

Set `delay_ms = 0` to start immediately. For file drags and tiled moves, speed increases linearly toward the edge of the usable area.

When dragging a card in overview, the zone starts at the screen edge, even with a panel there. Speed increases quadratically as the pointer approaches the edge. Halfway through the zone you get a quarter of `max_speed`, reaching full speed at the edge. Overview zoom scales the visible movement. Moving out of the zone stops scrolling immediately. Wheel or two-finger input pauses automatic scrolling on that axis, which waits for the delay again after the input ends.

## Detached tabs and panels

Applications that support `xdg-toplevel-drag-v1`, such as Chromium-based browsers, can tear off a tab and drop it back onto another window to merge or dock it. No configuration is needed.

## Dwell click

```toml
[input.dwell_click]
enabled = false
delay_ms = 150
dwell_ms = 500
motion_threshold = 5.0
default_mode = "left"
mode_locked = false

[input.dwell_click.indicator]
enabled = true
color = "#7fc8ffa0"
width = 4.0
# radius = 18.0
```

Click automatically after keeping the pointer still within `motion_threshold` logical pixels.

| Key                 | Default       | Description                                                                         |
| ------------------- | ------------- | ----------------------------------------------------------------------------------- |
| `enabled`           | `false`       | Turn dwell clicking on or off.                                                      |
| `delay_ms`          | `150`         | Grace delay after pointer movement before the dwell timer starts, 0 to 10000.       |
| `dwell_ms`          | `500`         | Time the pointer must stay still to trigger a click, 1 to 10000.                    |
| `motion_threshold`  | `5.0`         | Movement radius in logical pixels allowed without restarting, 0.0 to 1000.0.        |
| `default_mode`      | `"left"`      | Mode after unlocked clicks: `"left"`, `"right"`, `"middle"`, `"double"`, `"drag"`.  |
| `mode_locked`       | `false`       | Keep the selected mode instead of returning to `default_mode` after a click.        |
| `indicator.enabled` | `true`        | Draw the progress ring around the pointer while dwelling.                           |
| `indicator.color`   | `"#7fc8ffa0"` | Ring color.                                                                         |
| `indicator.width`   | `4.0`         | Ring stroke width in logical pixels, 1.0 to 64.0.                                   |
| `indicator.radius`  | unset         | Outer ring radius in logical pixels, 4.0 to 256.0 (defaults to 75% of cursor size). |

Use `dwell-click-toggle`, `dwell-click-set-mode`, `dwell-click-toggle-lock`, and `dwell-click-cancel-drag` in keybinds or `umbriel msg action`, and `umbriel dwell-click-state` to inspect the live state.
