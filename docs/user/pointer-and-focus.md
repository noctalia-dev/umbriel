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
[layout]
drag_move_swap = false

[input]
client_window_drag = true
window_drag_toggle = "none"
mod_right_double_click = "none"
tiled_edge_resize = false
```

- Mod+drag moves any window. With the default `drag_move_swap = false`, the dragged tile follows the pointer and a drop inserts or splits at the pointer. With `drag_move_swap = true`, the dragged window stays parked. The smaller centre rectangle swaps positions, sizes, workspaces, and fullscreen state with the hovered window, even across monitors and layout modes. In scrolling and master a side or edge rectangle outside the source's own column shows the usual between-window insert hint, and release places the window between the same two neighbors; inside the source's own column it marks the half of the row beside the pointer, and release reorders the column. In dwindle it splits beside the hovered tile. A fullscreen tile offers only the centre swap target. Stacking and floating windows still follow the pointer. With an Umbriel [title bar](title-bars.md), dragging the bar moves it and a double-click maximizes it.
- Floating windows resize from their edges and corners without a modifier, with or without a title bar.
- Mod+right-drag resizes tiled windows from the nearest edge or corner.
- With `tiled_edge_resize = true`, dragging a tiled window's border, the gap beside it, or the outermost few pixels of the window, resizes it from that edge without a modifier, and the cursor shows the resize arrows there. Double-clicking the gap between two scrolling columns gives each half the screen, side by side; between other windows it gives them equal sizes. In the scrolling layout, double-clicking an outer edge with empty space beyond it stretches the window to the screen edge; a window stretched to the full width counts as maximized, so unmaximizing it brings back its old width. Between two windows each owns its half of the gap; where two gaps cross, the drag resizes both ways. Edges the layout cannot move, such as a dwindle tile's edge at the screen, and a maximized window's edges do nothing. In the scrolling layout, shrinking a window from its left or top edge leaves no space there: on release the window slides back to where that edge started. An edge drag grows a window no larger than maximizing it; use the extent actions for a [wide column](window-states.md#wide-columns).
- A floating window dropped mostly off-screen slides back until at least a quarter of it is visible.
- Stacking workspaces snap windows dropped on an edge or corner; see [Drop zones](layout-stacking.md#drop-zones-and-region-placement).

`client_window_drag = false` ignores move requests from applications, such as dragging their own title bar or the empty tab strip of a browser. Resizing from their borders and tearing off tabs still work.

`drag_move_swap` enables the swap move for tiled windows:

| Value   | Behavior                                                                                                                                                                                                                                                                                                                                                                                                                                |
| ------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `false` | The tile follows the pointer; every drop inserts or splits at the pointer. This is the default.                                                                                                                                                                                                                                                                                                                                         |
| `true`  | The dragged window stays parked. The centre rectangle swaps it with the hovered window, including workspaces and fullscreen state, across layout modes and outputs. Side and edge rectangles show the usual between-window insert hint in scrolling and master, or the half of the row beside the pointer inside the source's own column; dwindle keeps its parked side splits. Stacking and floating windows still follow the pointer. |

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

Speed rises toward the edge of the layout. `delay_ms = 0` starts at once.

## Detached tabs and panels

Applications that support `xdg-toplevel-drag-v1`, such as Chromium-based browsers, can tear off a tab and drop it back onto another window to merge or dock it. No configuration is needed.
