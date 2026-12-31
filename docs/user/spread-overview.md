# Spread Overview

The spread overview lays out windows from every workspace and output side by side on one screen, so you can pick any window directly. To see whole workspaces and move windows between them, use the [workspace overview](workspaces-overview.md) instead.

![The spread overview showing windows from two workspaces side by side over the wallpaper](assets/spread-overview.webp)

## Open and close

Run `overview-toggle spread`, or bind it like any [overview action](actions.md#overview):

```toml
[keybinds]
"Mod+Shift+O" = { action = "overview-toggle spread", repeat = false }
```

A [touchpad gesture](input.md#touchpad-gestures) set to `"overview_spread"` opens it following the fingers. Escape, clicking the background, or abandoning the opening swipe dismisses it and keeps the window that had focus. Closing it any other way, with `overview-toggle spread` again, `overview-close`, or the closing gesture, activates the highlighted window. `overview-close` and `overview-toggle` close either overview; `overview-open` and `overview-open spread` switch to their mode when the other one is up.

## Navigate

- Click a window or press Enter to activate it and return to its workspace.
- Arrows and Tab select cards.
- The close button, middle-click, or Delete closes a window.

Shortcut badges, close buttons, and title pills work as in the [workspace overview](workspaces-overview.md#keyboard-shortcuts).

## Workspace strip

Each output shows a strip of live miniatures of its workspaces, with each workspace's name underneath: a column along the left edge when the output's [`workspace_axis`](workspaces-configuration.md#workspace-axis) is vertical, a row along the top when it is horizontal. The active workspace's name is bold, and with `all_workspaces = false` its miniature also has a ring in `colors.border.focused`. The miniature under the pointer or a dragged card is filled with `colors.insert_hint`.

- Click a miniature to close the spread onto that workspace.
- Drag a window's card onto a miniature to move the window to that workspace, possibly on another output. The spread stays open.

## What it shows

Windows travel from their desktop positions. Inactive workspaces supply virtual origins above or below, or to the left or right, following each output's [`workspace_axis`](workspaces-configuration.md#workspace-axis). The grid assigns windows to nearby slots to reduce crossings, and never enlarges a window past its own size.

Each output shows its active workspace's background as a rounded inset behind the grid: the mirrored wallpaper with `workspace_wallpaper = true`, otherwise the `workspace_background` fill. Its corners follow `appearance.corner_radius` and its shadow follows `[appearance.shadow]`, colored by `colors.overview.shadow` (falling back to `colors.shadow` when omitted). Workspace thumbnails scale the shadow's softness and offset to their size.

Desktop widgets and other bottom-layer surfaces fade out while the spread is open. With `workspace_wallpaper = true` they still show in the workspace miniatures.

Pinned and minimized windows are included. Attached dialogs appear with their parent, and scratchpads are hidden as in the workspace overview.

## Settings

```toml
[overview.spread]
all_workspaces = true
all_outputs = true
workspace_strip = true
strip_size = 1.0
show_app_icon = false
```

| Key               | Default | Description                                                                                                   |
| ----------------- | ------- | ------------------------------------------------------------------------------------------------------------- |
| `all_workspaces`  | `true`  | Include every workspace. `false` includes only the active workspace on each output, with its pinned windows.  |
| `all_outputs`     | `true`  | Gather windows from every output onto the invoking one. `false` spreads each output's windows on that output. |
| `workspace_strip` | `true`  | Show a live miniature of each of the output's workspaces along its edge.                                      |
| `strip_size`      | `1.0`   | Miniature size multiplier, 0.25 to 4.0. The strip shrinks to fit every workspace within half the output.      |
| `show_app_icon`   | `false` | Show the application icon above the title when available and the card has room.                               |

Windows left out fade into the wallpaper during entry and return during dismissal.

The spread shares the workspace overview's live windows, decorations, and effects, and these [`[overview]` settings](workspaces-overview.md#settings-and-behavior): `background_blur`, `workspace_wallpaper`, `shortcuts`, `titles`, `close_buttons`, and `shortcut_keys`. It also uses `colors.overview.background_tint` and `[animation.overview]`, and the same [appearance](workspaces-overview.md#appearance).

Shells can tell the two overviews apart through the [`overview` event's](ipc.md#event-stream) `mode` field.
