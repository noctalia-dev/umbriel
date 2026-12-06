# Workspaces Overview

The overview displays every workspace and lets you navigate, focus, close, and move windows.

![The workspace overview showing the windows of each workspace](assets/workspaces-overview.webp)

## All-window spread

`umbriel msg overview-toggle spread` toggles a fullscreen spread of windows from every workspace and output on the invoking output. A [touchpad gesture](input.md#touchpad-gestures) set to `"overview_spread"` opens it following the fingers. It shares the workspace overview's live windows, decorations, and effects, and its settings: `background_blur`, `colors.overview.background_tint`, and `[animation.overview]`.

Windows travel from their desktop positions. Inactive workspaces supply virtual origins above or below, or to the left or right, following each output's `workspace_axis`. The grid assigns windows to nearby slots to reduce crossings, and never enlarges a window past its own size.

Each output shows its active workspace's background as a rounded inset behind the grid: the mirrored wallpaper with `workspace_wallpaper = true`, otherwise the `workspace_background` fill. Its corners follow `appearance.corner_radius` and its shadow follows `[appearance.shadow]`.

Click a window or press Enter to activate it and return to its workspace. Arrows and Tab select cards; the close button, middle-click, or Delete closes a window. Escape, clicking the background, or `overview-toggle spread` again dismisses the spread. `overview-close` and `overview-toggle` close either mode; `overview-open` and `overview-open spread` switch to their mode when the other one is up. Shortcut badges, close buttons, and title pills work as in the workspace overview. Attached dialogs appear with their parent, and a shown scratchpad fades out in place over the opening. Pinned and minimized windows are included.

Shells can distinguish the modes through the overview event's `mode` field.

### Spread settings

```toml
[overview.spread]
all_workspaces = true
all_outputs = true
```

`all_outputs = false` spreads each monitor’s windows on that monitor. `all_outputs = true` gathers windows from every monitor onto the invoking monitor. `all_workspaces = false` includes only the active workspace on each included monitor, including its pinned windows. Other windows fade into the wallpaper during entry and return during dismissal.

## Settings and behavior

```toml
[overview]
zoom = 0.5
scroll_factor_horizontal = 1.0
scroll_factor_vertical = 1.0
background_blur = true
workspace_wallpaper = true
shortcuts = true
titles = true
close_buttons = true
shortcut_keys = "1234567890"
```

| Key                        | Default        | Description                                                  |
| -------------------------- | -------------- | ------------------------------------------------------------ |
| `zoom`                     | `0.5`          | Workspace preview scale from 0.1 to 0.75.                    |
| `scroll_factor_horizontal` | `1.0`          | Horizontal gesture and wheel sensitivity.                    |
| `scroll_factor_vertical`   | `1.0`          | Vertical gesture and wheel sensitivity.                      |
| `background_blur`          | `true`         | Blur the desktop behind the overview.                        |
| `workspace_wallpaper`      | `true`         | Show each output's background inside its workspace previews. |
| `shortcuts`                | `true`         | Show and accept keyboard shortcut badges.                    |
| `titles`                   | `true`         | Show each window's title along the bottom of its card.       |
| `close_buttons`            | `true`         | Show a close button on each card.                            |
| `shortcut_keys`            | `"1234567890"` | Preferred keys for shortcut badges.                          |

Background blur uses `[appearance.blur]`. Preview backgrounds use `colors.overview.workspace_background` when wallpaper mirroring is disabled or no background surface is available.

### Open and navigate

Press `Mod+O` by default, or use an [overview action](actions.md#overview). Opening the overview fades scratchpads out inside their workspace previews and hides pinned windows temporarily.

- Click a window to focus it and close the overview.
- Click a card's close button, or middle-click the card, to close the window.
- Drag a window to move it to another workspace.
- Use the wheel to navigate vertically and Shift+wheel horizontally.
- Use a four-finger swipe up to open the overview and down to close it, or bind other directions in [touchpad gestures](input.md#touchpad-gestures).

Two-finger scrolling and three-finger swipes navigate continuously. Movement along the output's [workspace axis](workspaces.md#workspace-axis) moves between workspaces. Movement across it pans a scrolling workspace preview. Dwindle and Master layouts have no strip to pan.

While a window card drag is held, scrolling stays live and both dimensions use the same mechanic: two-finger travel pans the layout strip across the workspace axis and the workspace rows along it, and holding the dragged card near a screen edge slides whichever dimension runs toward it with [drag edge scroll](pointer-and-focus.md#drag-edge-scroll) (the strip at its ends, the workspace rows at theirs). The rows never step to another workspace under the hold; releasing drops the window on the workspace under the pointer, which then becomes active.

Touchpad `natural_scroll` controls gesture direction. The horizontal and vertical overview factors adjust gesture distance and wheel sensitivity without changing application scrolling.

#### Which window actions act on

One card carries the full focused-border color while the overview is open. It is the target for focus, close, and other window actions. Each other workspace keeps a fainter marker showing which card will receive focus when selected.

The current output follows the cursor. Output-changing actions move the cursor to their destination as usual.

#### Keyboard shortcuts

Normal `[keybinds]` remain active in the overview. Directional focus actions select neighboring cards, and workspace or output actions keep their normal fallback behavior.

Shortcut badges provide direct, unmodified key sequences for visible window cards. When there are more cards than keys, Umbriel creates multi-key labels. Backspace removes the last key from a pending sequence. Escape clears the sequence first and closes the overview when no sequence is pending.

Set `shortcuts = false` to disable badges. A normal keybind takes precedence over a badge. `shortcut_keys` must contain at least two unique printable ASCII characters.

### Move windows

Drag a window onto another workspace preview to move it. In a dynamic workspace list, dropping into a gap creates a workspace at that position. Static workspace inventories accept drops only onto existing previews.

The destination layout shows an insertion preview before the drop. Empty dynamic workspaces may disappear immediately after their last window is moved or closed.

### Appearance

Overview cards reuse each window's borders, corner radius, opacity, blur, and color presentation. Shortcut badges use `colors.overview.badge`. Close buttons match the title-bar close button: its size, corner radius, glyph and `button_glyph` visibility, background setting, hover and press tint, and colors (`colors.title_bar.close`, `close_glyph`, and `close_glyph_hover`). Title pills use `colors.background` and `colors.text_primary` with the title-bar font.

Configure overview colors under [`[colors.overview]`](appearance.md#overview-colors).
