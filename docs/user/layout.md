# Layouts

A layout decides how windows share a workspace. Umbriel has four; each workspace uses one, and most people pick one and keep it. The default is [scrolling](layout-scrolling.md), so you only need to set a layout if you want something else.

## Choose a layout

Set the default for every workspace:

```toml
[layout]
mode = "scrolling"  # "scrolling", "dwindle", "master", or "stacking"
```

Set a different default for every workspace on one output, including dynamic workspaces:

```toml
[output.DP-1.layout]
mode = "master"
```

See [Outputs](outputs.md#layout-mode). Change the current workspace at runtime with `workspace-set-layout <mode>`. See [Actions](actions.md#argument-forms) and [Per-workspace layout](workspaces-configuration.md#per-workspace-layout).

## The four layouts

| Layout                                     | Best for                                      | How windows are arranged                                                                     |
| ------------------------------------------ | --------------------------------------------- | -------------------------------------------------------------------------------------------- |
| [Scrolling](layout-scrolling.md) (default) | Readable widths however many windows are open | Columns in a strip that scrolls through the output; a column can stack several windows.      |
| [Dwindle](layout-dwindle.md)               | Filling the screen automatically              | Each new window splits the focused tile in two, giving ever smaller tiles.                   |
| [Master](layout-master.md)                 | One main window with a side stack             | Main windows in a master area, the rest sharing one stack beside it or two stacks around it. |
| [Stacking](layout-stacking.md)             | Freeform, overlapping windows                 | Windows float at their own size and position, with optional title bars and edge snapping.    |

### Scrolling

![A centered column in a scrolling strip, its neighbors cut off at both edges of the output](assets/layout-scrolling.webp)

### Dwindle

![Four windows splitting the output in the dwindle layout](assets/layout-dwindle.webp)

### Master

![A master window beside a stack of three in the master layout](assets/layout-master.webp)

### Stacking

![Three windows with title bars overlapping in the stacking layout](assets/layout-stacking.webp)

## Settings for every layout

```toml
[layout]
gap = 8
extent_presets = [0.333, 0.5, 0.667]
new_exits_fullscreen = []  # "tiled", "floating", "pinned", "all", or an array such as ["tiled", "floating"]
client_maximize = "column"  # or "edges"
new_floating_placement = "center"
```

| Key                    | Default               | Description                                                                                                                                                                                                                                                                                                         |
| ---------------------- | --------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `gap`                  | `8`                   | Gap between windows in logical pixels.                                                                                                                                                                                                                                                                              |
| `extent_presets`       | `[0.333, 0.5, 0.667]` | Fractions used by primary and secondary extent cycle actions, in any order; cycling steps by size. Values run `0.1` to `4.0`; above `1.0` they apply only to scrolling columns (see [Wide columns](window-states.md#wide-columns)).                                                                                 |
| `new_exits_fullscreen` | `[]`                  | Kinds of arriving window that make a fullscreen window on the workspace leave fullscreen. See [Leaving fullscreen](#leaving-fullscreen).                                                                                                                                                                            |
| `client_maximize`      | `"column"`            | What a tiled or stacking window's own maximize button does: `"column"` uses normal layout maximize like `window-toggle-maximize`, `"edges"` fills the usable area without struts, gaps, or borders like `window-toggle-maximize-to-edges`. See [Maximize and fullscreen](window-states.md#maximize-and-fullscreen). |

### Opening floating windows

`new_floating_placement` controls where ordinary floating windows open in all four layouts. Set it under `[layout]` or override `layout.new_floating_placement` in a `[[workspace]]` rule.

| Value                | Placement                                                                                                                              |
| -------------------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| `"center"` (default) | Center the window. In [stacking](layout-stacking.md), shift it diagonally to avoid covering another window.                            |
| `"cursor"`           | Center the window under the pointer and move it inward near edges.                                                                     |
| `"random"`           | Choose a random position within the available area. Windows can overlap.                                                               |
| `"remaining"`        | Try the center first, then sample a grid and minimize total overlap with other floating windows. Tiled windows underneath are ignored. |

The grid scales with logical output size, from 9 × 9 at 1920 × 1080 to 18 × 18 at 3840 × 2160. Equally good positions favor the center. A narrow gap between samples can be missed.

Cursor placement keeps the window on its destination workspace. It falls back to the default when that workspace is inactive, the pointer is unavailable, on another output or over a layer surface, the overview is open, or the output has a fullscreen window.

The three alternative modes keep the frame inside the available area, including gaps and struts, when its size permits. Explicit positions, parented dialogs and scratchpads keep their own placement. Changing this setting leaves existing windows in place.

### Leaving fullscreen

`new_exits_fullscreen` selects which kinds of window make a fullscreen window leave fullscreen when they arrive on its workspace. A window arrives when it opens there, is moved there from another workspace or output, is dropped there by drag-and-drop, or returns there from a scratchpad.

| Value        | Arriving window                                 |
| ------------ | ----------------------------------------------- |
| `"tiled"`    | A tiled window in the Dwindle or Master layout. |
| `"floating"` | A floating window that is not pinned.           |
| `"pinned"`   | A pinned window.                                |
| `"all"`      | Any window.                                     |

A string selects one kind and an array selects several. The empty array, the default, disables the behavior. In the scrolling layout a tiled window opens as a column beside the fullscreen one and the strip scrolls to it, so it never exits fullscreen.

### Struts

```toml
[layout.struts]
left = 0
right = 0
top = 0
bottom = 0
```

Positive struts reserve extra space inside layer-shell exclusive zones. Negative values let tiled windows extend beneath panels or beyond an output edge. The cursor, random and remaining placement modes respect positive struts and keep floating windows inside the usable output. Popups ignore struts.

All layouts support `Mod+Right-drag` resizing. Drag from an edge to resize one axis or from a corner to resize both.

## Tab groups

Windows in a scrolling column or a master area can be grouped into tabs. See [Tab groups](tab-groups.md).

## Sizing and window states

How extent actions resize each layout, wide columns, floating windows, dialogs, minimize, maximize, and fullscreen are described in [Window sizing and states](window-states.md).
