# Actions

Actions are the compositor's verbs. Bind one under `[keybinds]`, attach it to a [hot corner](keybinds.md#hot-corners) or [hot edge](keybinds.md#hot-edges), or run it with `umbriel msg <action>`. `umbriel msg --help` prints this same list, with the same wording and the same grouping. See [Keybinds](keybinds.md) for chord syntax, [IPC](ipc.md#actions) for the typed request programs send instead of words, and the [event stream](ipc.md#event-stream) that reports what an action changed.

## Argument forms

Arguments follow the action name as separate words. On the command line each word is a shell argument. In config strings words split on whitespace, and single quotes, double quotes, and backslash escapes group a word containing spaces, as in `"Mod+W" = "workspace-switch 'My web'"`. `spawn` and `spawn-floating` take the rest of a config string verbatim; on the command line their remaining words are joined with single spaces and run through the shell, so pass a command needing shell quoting as one quoted argument. `--output <output>`, `--window <window-id>`, `--index <1-64>`, `--create`, and `--pull` qualify some actions; they may appear anywhere after the action name, with the value as the next word. `<angle>` forms are required, `[bracket]` forms are optional.

| Form                                                               | Meaning                                                                                                                                                                                                                                                              |
| ------------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `<cmd...>`                                                         | Command line, run through the shell: `spawn kitty`                                                                                                                                                                                                                   |
| `<name>`                                                           | Submap to enter; `submap reset` leaves one level                                                                                                                                                                                                                     |
| `<name> [--create] [--pull] \| --index <1-64> [--output <output>]` | Global workspace name (with `--create` to create on demand or `--pull` to pull to the focused output; a bare number is always a name, never a position), or `--index <1-64>` for a 1-based position on the focused or `--output` output                              |
| `<output>`                                                         | Connector or monitor name from `umbriel outputs`                                                                                                                                                                                                                     |
| `<window-id>`                                                      | Window id from `umbriel windows`                                                                                                                                                                                                                                     |
| `[<window-id>]`                                                    | The same id; the bare action targets the focused window                                                                                                                                                                                                              |
| `[<output>]`                                                       | Connector or monitor name. Bare `dpms-off` and `dpms-on` target every configured output                                                                                                                                                                              |
| `[<scratchpad>]`                                                   | Scratchpad name. The bare form selects the implicit `default` scratchpad, which exists only when no named scratchpads are configured                                                                                                                                 |
| `<fraction>`                                                       | `0.1` to `4.0` of the column extent (above `1.0` spans several viewports, scrolling only), or `0.1` to `1.0` of the usable area for a floating window                                                                                                                |
| `<delta>`                                                          | Signed `-0.9` to `0.9`; the result clamps to `0.1` and to the layout's ceiling (`4.0` for scrolling columns, `1.0` otherwise)                                                                                                                                        |
| `<nits> [--output <output>]`                                       | SDR reference white in cd/m2, `80` to `1000`; add `--output <output>` to select one output, otherwise the preferred output                                                                                                                                           |
| `<scrolling\|dwindle\|master\|stacking\|toggle [mode1 mode2 ...]>` | Layout mode for `workspace-set-layout`; `toggle` cycles scrolling, dwindle, master, stacking; `toggle mode1 mode2 ...` cycles only the listed modes (two or more, each once) in order, switching to the first from an unlisted mode, as in `toggle scrolling master` |
| `<scrolling\|dwindle\|master>`                                     | Temporary layout template for `workspace-arrange`; stacking is not a valid template                                                                                                                                                                                  |
| `<normal\|tabbed>`                                                 | How `column-set-display` shows the rows around the focused window: stacked, or as a tab group                                                                                                                                                                        |
| `<index>`                                                          | Tab position for `column-focus-tab`, counted from `1` within the focused tab group; negative counts back from the last tab, `-1`                                                                                                                                     |
| `[spread]`                                                         | `overview-open` and `overview-toggle`: the window spread instead of the workspace overview                                                                                                                                                                           |
| `[skip-confirmation]`                                              | `session-quit` only: quit without the on-screen confirmation                                                                                                                                                                                                         |
| `<anchor> <x> <y> [--window <window-id>]`                          | `window-move-to` only: an anchor from [Float, size, and position](window-rules-placement.md#float-size-and-position) and signed offsets in logical pixels. Right and bottom anchors measure inward from those edges; the result is kept inside the usable area       |
| `<delta-x> <delta-y> [--window <window-id>]`                       | `window-move-by` only: signed offsets in logical pixels from the current position, kept inside the usable area                                                                                                                                                       |
| `<dx> <dy>`                                                        | `window-move-split` only: signed fractions of the usable width and height, each `-0.9` to `0.9`, right and down positive; `0` skips that axis                                                                                                                        |
| `<opacity\|reset> [--window <window-id>]`                          | `window-set-opacity` only: opacity in `0.0` to `1.0`, or `reset` to return to the window rules. The value overrides window rules until reset or the window closes                                                                                                    |
| `<delta> [--window <window-id>]`                                   | `window-modify-opacity` only: signed non-zero opacity change in `-1.0` to `1.0`, clamped to `0.0`..`1.0`                                                                                                                                                             |

Effect `set` and `cycle` take the preset or pool name as a word and the target as `--window <window-id>` (window, backdrop, and border effects) or `--output <output>` (screen effects). For example, `effect-screen-set cinema --output vendor/panel` selects `cinema` on output `vendor/panel`, and `effect-window-cycle --window <window-id>` cycles that window's current pool. Omit the target for the focused window or preferred output. Cursor actions take no target. `off` is accepted only by `set`.

Named `set` and successful `cycle` create a runtime override and clear suppression. `set off` and `toggle` suppress without forgetting the selected member; `reset` clears the override, suppression, and history, then resolves configuration. An unnamed cycle needs an underlying pool; an empty pool cannot cycle. See [Effects](effects.md) for selection and owner lifetimes.

## Apps

| Action                    | Effect                                          |
| ------------------------- | ----------------------------------------------- |
| `spawn <cmd...>`          | Run a command with a launch activation token    |
| `spawn-floating <cmd...>` | Run a command whose first window opens floating |

## Screencasting

Select one screen or window normally. The selected source starts sharing immediately, and the actions below can later change it while keeping the same PipeWire stream alive. Shares containing several selected sources remain fixed.

The first set or follow action during an active share opens an Umbriel confirmation panel. Enter, or repeat a target-changing action, to approve it. Any other key or pointer click dismisses the panel and cancels only that pending action. A later action asks again. Once approved, target changes are immediate until the share ends. Set [`screencast.disable_dynamic_confirmation`](configuration.md#screencast) to `true` to skip this protection.

Changing a window stream to an output, or an output stream to a window, is supported. Follow mode lasts only for the active portal session. Be careful with window following because focusing a private window immediately shares it.

| Action                                | Effect                                           |
| ------------------------------------- | ------------------------------------------------ |
| `screencast-clear`                    | Pause the screencast and stop following          |
| `screencast-follow-output`            | Follow the focused output                        |
| `screencast-follow-stop`              | Stop following and keep the current target       |
| `screencast-follow-window`            | Follow the focused window                        |
| `screencast-set-output [<output>]`    | Share the focused output, or the selected output |
| `screencast-set-window [<window-id>]` | Share the focused window, or the selected window |

## Screenshots

| Action                                     | Description                              |
| ------------------------------------------ | ---------------------------------------- |
| `screenshot-all [<options>]`               | Capture all enabled outputs in one image |
| `screenshot-output [<output>] [<options>]` | Capture the focused or named output      |
| `screenshot-region [<options>]`            | Select a region of the desktop           |
| `screenshot-window [<options>]`            | Capture the focused window               |

Options apply to that screenshot only. Anything you leave out follows your settings. Each switch also has a `--no-` form, such as `--no-copy-to-clipboard`.

| Option                                                 | Effect                                                                                              | Without a shell |
| ------------------------------------------------------ | --------------------------------------------------------------------------------------------------- | --------------- |
| `--pick`                                               | Click the output to capture, if you have more than one. Only for `screenshot-output` without a name | Works           |
| `--freeze-screen`                                      | Freeze the screen while you select. For regions and `--pick`                                        | Works           |
| `--confirm-region`                                     | Wait for confirmation after you select a region                                                     | Works           |
| `--save-to-file`, `--copy-to-clipboard`                | Choose where the screenshot goes                                                                    | Works           |
| `--directory <dir>`                                    | Save in another directory. In a keybind, use an absolute path or start with `~/`                    | Works           |
| `--pipe <command>`                                     | Send the PNG to a command and nowhere else                                                          | Works           |
| `--annotate`                                           | Open the shell's editor                                                                             | Error           |
| `--skip-annotate-on-copy-save`                         | Skip the editor after Ctrl+C or Ctrl+S in a region selection                                        | Error           |
| `--remember-last-region`                               | Start from the last region you selected                                                             | Error           |
| `--show-cursor`                                        | Include the pointer                                                                                 | Error           |
| `--format <png\|jpeg\|webp\|jxl>`, `--quality <1-100>` | Choose the image format and quality                                                                 | Error           |
| `--filename-pattern <pattern>`, `--append-mode-suffix` | Name the file                                                                                       | Error           |
| `--pipe-to-command`, `--pipe-command <command>`        | Run the shell's screenshot command on the finished image                                            | Error           |

The options marked Error need a running [shell that handles screenshots](#screenshot-delivery). `--pipe` bypasses the shell, so it only combines with `--pick`, `--freeze-screen` and `--confirm-region`.

```toml
[keybinds]
"Mod+Print" = "screenshot-region --freeze-screen --annotate"
"Mod+Shift+Print" = "screenshot-output --pick --no-save-to-file"
```

To capture an open menu, use an action that captures right away, or add `--freeze-screen` to a region. A live region or `--pick` captures only after you choose.

### Screenshot delivery

Output, desktop and window actions capture immediately unless you use `--pick`. Each output or window uses its native pixel size. A combined image follows the desktop layout at the highest output scale, with black gaps. Capture exclusions apply and a protected window cannot be captured directly. The combined image and the sum of the source images must each fit within 67,108,864 pixels.

Once the session is fully locked, `screenshot-output` and `screenshot-all` capture only the lock screen, without the pointer. An output without a lock surface shows a solid color. Window capture and interactive selection stay unavailable until you unlock. Screenshots are unavailable during lock transitions, while the session is inactive or if the locker exits unexpectedly.

By default, `screenshot-region` freezes the desktop and waits for confirmation after you drag a box. Press Enter or Space to use the [configured destinations](configuration.md#screenshot). Press Ctrl+C to copy the selection to the clipboard without saving a file, even if `copy_to_clipboard` is `false`. Ctrl+C is unavailable with `--pipe`.

Set [`confirm_region`](configuration.md#screenshot) to `false` to capture on mouse release. Set [`freeze_screen`](configuration.md#screenshot) to `false` to keep the desktop live.

You can request a region, display or color picker while holding a mouse button or dragging. Finish the click or drag normally, then make your selection. With `freeze_screen` enabled, the image shows the moment you pressed the shortcut. Escape cancels the request even before you release the button.

You can also select a region over the cheatsheet, quit dialog, workspace overview, window spread or window switcher, or while a game locks or confines the pointer. Starting a selection cancels a touchpad swipe. Permission prompts, active input capture and active touchscreen contacts block selection.

You can use bindings for all four screenshot actions while holding the [window switcher](workspaces-overview.md#window-switcher) open. For example, after pressing Alt+Tab, keep holding Alt and press Print to run your Print screenshot action. An explicit Alt+Print binding takes priority, even if it runs on release. During a window move or resize, Print also works while you hold Mod unless you bind Mod+Print. While the switcher is open, `screenshot-window` captures the window that had focus before you opened it.

Drag across one or more outputs. By default, drag inside the box to move it, drag an edge or corner to resize it, or drag outside to start over. The arrow keys move the box by one logical pixel, or ten with Shift. Ctrl+A selects the desktop. Press Escape to cancel. Right-click also cancels unless a [move and resize modifier](configuration.md#screenshot) is configured. The selected area uses the highest scale among the outputs it touches.

Umbriel’s own actions and `umbriel msg` omit the pointer. A shell can take over these actions while it is running. The selection and delivery then follow the shell’s settings, and only the shell receives the image and the separate pointer, when visible. Actions with `--pipe` are never handed over.

With `umbriel_screen_capture_manager_v1`, a shell can also ask Umbriel to restore a selection, pick a display, sample a color or freeze all outputs at their native resolutions for annotation. Click the display or color to choose it. The magnifier shows the sampled color in hex and RGB. Scroll to zoom and use the arrow keys to move one physical pixel, or ten with Shift. Press Escape to cancel.

When a shell asks for region confirmation, press Ctrl+C to request a copy or Ctrl+S to request a file. Enter keeps the shell’s delivery settings. Space does the same unless it is the region modifier. With interface version 2 a shell can specify its own region modifier, border, dimming, hint and dimensions for each selection.

The [default keybinds](keybinds.md#default-keybinds) use Print for a region, Shift+Print for all displays and Ctrl+Print for the focused window. To capture one display, bind `screenshot-output`. Add a name from `umbriel outputs` to always capture the same one.

```toml
[keybinds]
"Ctrl+Shift+Print" = "screenshot-output"
"Ctrl+Alt+Print" = "screenshot-output DP-1"
```

To handle a screenshot yourself, append `--pipe '<command>'` to any screenshot action. Supply a shell command that accepts PNG data on standard input. Only the command receives that capture.

## Focus

| Action                           | Effect                                                |
| -------------------------------- | ----------------------------------------------------- |
| `column-focus-first`             | Focus the first column in the workspace               |
| `column-focus-last`              | Focus the last column in the workspace                |
| `column-focus-tab <index>`       | Focus a tab of the focused tab group by its position  |
| `column-focus-tab-next`          | Focus the next tab in the focused tab group           |
| `column-focus-tab-previous`      | Focus the previous tab in the focused tab group       |
| `output-focus-down`              | Focus the output below                                |
| `output-focus-left`              | Focus the output to the left                          |
| `output-focus-next`              | Focus the next output, wrapping around                |
| `output-focus-previous`          | Focus the previous output, wrapping around            |
| `output-focus-right`             | Focus the output to the right                         |
| `output-focus-up`                | Focus the output above                                |
| `window-focus <window-id>`       | Focus a window, revealing it from a hidden scratchpad |
| `window-focus-down`              | Focus the window below                                |
| `window-focus-last`              | Focus the previously focused window                   |
| `window-focus-left`              | Focus the window to the left                          |
| `window-focus-next`              | Focus the next window in layout order                 |
| `window-focus-or-output-down`    | Focus down, or the output below at the edge           |
| `window-focus-or-output-left`    | Focus left, or the output left at the edge            |
| `window-focus-or-output-right`   | Focus right, or the output right at the edge          |
| `window-focus-or-output-up`      | Focus up, or the output above at the edge             |
| `window-focus-or-workspace-down` | Focus down, or the next workspace at the edge         |
| `window-focus-or-workspace-up`   | Focus up, or the previous workspace at the edge       |
| `window-focus-previous`          | Focus the previous window in layout order             |
| `window-focus-right`             | Focus the window to the right                         |
| `window-focus-switch-floating`   | Focus the last window of the opposite floating state  |
| `window-focus-up`                | Focus the window above                                |
| `window-focus-warp <window-id>`  | Focus or reveal a window and warp the cursor to it    |
| `workspace-focus-last`           | Focus the previously active workspace                 |

Directional focus follows the layout's navigation when a tiled window has focus. When a floating window has focus, it searches a 90-degree sector from that window's center and picks the nearest eligible floating window by straight-line distance between centers. Exact diagonals count as left or right, and workspace order breaks distance ties. Use `window-focus-switch-floating` to switch between tiled and floating windows.

If there is no target in the requested direction, the plain directional actions leave focus in place. The `window-focus-or-output-*` and `window-focus-or-workspace-*` actions try the same search before moving to another output or workspace.

## Move & size

Sizing rules per layout live in [Window sizing and states](window-states.md#extent-actions).

| Action                                                                                         | Effect                                                      |
| ---------------------------------------------------------------------------------------------- | ----------------------------------------------------------- |
| `column-center`                                                                                | Center the focused column in the viewport                   |
| `column-move-left`                                                                             | Move the focused column one position left                   |
| `column-move-right`                                                                            | Move the focused column one position right                  |
| `column-move-to-first`                                                                         | Move the focused column to the first position               |
| `column-move-to-last`                                                                          | Move the focused column to the last position                |
| `column-move-to-output-down`                                                                   | Move the focused column to the output below                 |
| `column-move-to-output-left`                                                                   | Move the focused column to the output left                  |
| `column-move-to-output-right`                                                                  | Move the focused column to the output right                 |
| `column-move-to-output-up`                                                                     | Move the focused column to the output above                 |
| `layout-master-count-decrease`                                                                 | Demote the last master window to the stack                  |
| `layout-master-count-increase`                                                                 | Promote the first stack window to master                    |
| `layout-scroll-down`                                                                           | Scroll the strip toward its end                             |
| `layout-scroll-drag`                                                                           | Pan the strip while the bound button is held                |
| `layout-scroll-left`                                                                           | Scroll the strip toward its start                           |
| `layout-scroll-right`                                                                          | Scroll the strip toward its end                             |
| `layout-scroll-up`                                                                             | Scroll the strip toward its start                           |
| `layout-toggle-split`                                                                          | Toggle the focused tile's dwindle split direction           |
| `window-center`                                                                                | Center the focused floating window on its output            |
| `window-consume-from-left`                                                                     | Pull the left column's window into the focused column       |
| `window-consume-from-right`                                                                    | Pull the right column's window into the focused column      |
| `window-consume-left`                                                                          | Stack the focused window into the column left               |
| `window-consume-or-expel-left`                                                                 | Split the window out, or stack it into the column left      |
| `window-consume-or-expel-right`                                                                | Split the window out, or stack it into the column right     |
| `window-consume-right`                                                                         | Stack the focused window into the column right              |
| `window-cycle-primary-extent`                                                                  | Cycle the focused area's primary extent through presets     |
| `window-cycle-primary-extent-back`                                                             | Cycle the primary extent presets in reverse                 |
| `window-cycle-secondary-extent`                                                                | Cycle the focused area's secondary extent through presets   |
| `window-cycle-secondary-extent-back`                                                           | Cycle the secondary extent presets in reverse               |
| `window-modify-height-down <delta>`                                                            | Resize the focused window from its bottom edge              |
| `window-modify-height-up <delta>`                                                              | Resize the focused window from its top edge                 |
| `window-modify-primary-extent <delta>`                                                         | Change the focused area's primary extent by a fraction      |
| `window-modify-secondary-extent <delta>`                                                       | Change the focused area's secondary extent by a fraction    |
| `window-modify-width-left <delta>`                                                             | Resize the focused column from its left edge                |
| `window-modify-width-right <delta>`                                                            | Resize the focused column from its right edge               |
| `window-move-by <delta-x> <delta-y> [--window <window-id>]`                                    | Move the floating window by logical pixels                  |
| `window-move-down`                                                                             | Move down in its column, or a float to the bottom edge      |
| `window-move-drag`                                                                             | Move the window under the pointer with the held button      |
| `window-move-left`                                                                             | Move the focused window left, or a float to the left edge   |
| `window-move-or-output-down`                                                                   | Move down, or the column to the output below                |
| `window-move-or-output-left`                                                                   | Move the column left, or to the output left                 |
| `window-move-or-output-right`                                                                  | Move the column right, or to the output right               |
| `window-move-or-output-up`                                                                     | Move up, or the column to the output above                  |
| `window-move-or-workspace-down`                                                                | Move down, or to the next workspace at the edge             |
| `window-move-or-workspace-up`                                                                  | Move up, or to the previous workspace at the edge           |
| `window-move-right`                                                                            | Move the focused window right, or a float to the right edge |
| `window-move-split <dx> <dy>`                                                                  | Move a divider beside the focused tile by a fraction        |
| `window-move-to <anchor> <x> <y> [--window <window-id>]`                                       | Move the floating window to an anchored position            |
| `window-move-to-output-down`                                                                   | Move the focused window to the output below                 |
| `window-move-to-output-left`                                                                   | Move the focused window to the output left                  |
| `window-move-to-output-next`                                                                   | Move the focused window to the next output                  |
| `window-move-to-output-previous`                                                               | Move the focused window to the previous output              |
| `window-move-to-output-right`                                                                  | Move the focused window to the output right                 |
| `window-move-to-output-up`                                                                     | Move the focused window to the output above                 |
| `window-move-up`                                                                               | Move up in its column, or a float to the top edge           |
| `window-resize-drag`                                                                           | Resize the window under the pointer with the held button    |
| `window-set-primary-extent <fraction>`                                                         | Set the focused area's primary extent fraction              |
| `window-set-secondary-extent <fraction>`                                                       | Set the focused area's secondary extent fraction            |
| `window-set-region <left\|right\|top\|bottom\|top_left\|top_right\|bottom_left\|bottom_right>` | Place the stacking window in a half or quarter              |
| `window-clear-region`                                                                          | Restore the window's normal position and size               |
| `window-swap-down`                                                                             | Swap with the window below                                  |
| `window-swap-left`                                                                             | Swap with the window to the left                            |
| `window-swap-next`                                                                             | Swap with the next window in layout order                   |
| `window-swap-previous`                                                                         | Swap with the previous window in layout order               |
| `window-swap-right`                                                                            | Swap with the window to the right                           |
| `window-swap-up`                                                                               | Swap with the window above                                  |

`window-set-region` works on ordinary eligible windows in stacking, including explicitly floating windows and windows of a floating scratchpad. It rejects windows above tiling layouts, tiled, attached, fullscreen, and pinned windows, and regions smaller than the client's minimum size. Invalid requests leave placement and restore geometry unchanged. Repeating the current region is idempotent; choosing another region preserves the original normal box. `window-clear-region` restores that box and is a no-op without a placement. Setting a retained region while maximized leaves maximize and applies the region. Maximize and fullscreen round trips preserve placement within stacking; manual movement or resizing ends it. These actions remain available when `layout.stacking.drop_zones` is disabled, since that option controls pointer drop zones only.

`window-move-split` takes signed fractions of the usable width and height: negative is left/up, positive is right/down, and zero skips that axis. The numbers say where the divider goes, so the focused window grows or shrinks depending on which side of it the divider lies. It moves the shared divider on the requested side of the focused tile, or the opposite divider in the same direction if there is none on the requested side. The divider stops at the layout's size limits. An axis without a shared divider does nothing, as does the whole action for floating or fullscreen focus. In centered master, the other master edge moves too, keeping the master centered.

```toml
[keybinds]
"Mod+Ctrl+Left" = "window-move-split -0.02 0"
"Mod+Ctrl+Down" = "window-move-split 0 0.02"
"Mod+Ctrl+Up" = "window-move-split 0 -0.02"
"Mod+Ctrl+Right" = "window-move-split 0.02 0"
```

## Windows

`window-toggle-floating` requires a tiling layout. Windows in a stacking layout already float and cannot be tiled individually.

| Action                                                       | Effect                                                     |
| ------------------------------------------------------------ | ---------------------------------------------------------- |
| `column-hide-tab-bar`                                        | Hide the focused tab group's bar; its tabs take the space  |
| `column-move-tab-next`                                       | Move the focused tab one place later among its tabs        |
| `column-move-tab-previous`                                   | Move the focused tab one place earlier among its tabs      |
| `column-set-display <normal\|tabbed>`                        | Show the rows around the focused window as tabs or stacked |
| `column-show-tab-bar`                                        | Show the focused tab group's bar                           |
| `column-toggle-tab-bar`                                      | Show or hide the focused tab group's bar                   |
| `column-toggle-tabbed`                                       | Tab the rows around the focused window, or stack its tabs  |
| `window-close [<window-id>]`                                 | Close the focused window, or the given window              |
| `window-kill [<window-id>]`                                  | Forcefully close the focused or given window's client      |
| `window-minimize [<window-id>]`                              | Minimize the focused floating window, or the given window  |
| `window-modify-opacity <delta> [--window <window-id>]`       | Adjust the window's opacity by a signed delta              |
| `window-restore-minimized`                                   | Restore the latest minimized window on this workspace      |
| `window-set-opacity <opacity\|reset> [--window <window-id>]` | Set the window's opacity or reset it to default            |
| `window-toggle-floating [<window-id>]`                       | Float or tile the focused window, or the given window      |
| `window-toggle-fullscreen`                                   | Toggle fullscreen or exit a window covering the focus      |
| `window-toggle-maximize`                                     | Toggle maximize for the focused window                     |
| `window-toggle-maximize-to-edges`                            | Toggle maximize without gaps, struts, or borders           |
| `window-toggle-pinned`                                       | Pin the focused window above other windows                 |
| `window-toggle-windowed-fullscreen`                          | Tell the window it is fullscreen while it keeps its size   |

Which windows minimize and how they come back is described in [Minimize](window-states.md#minimize).

`window-close` asks the application to close a window. `window-kill` forcefully closes its client, even if it ignores close requests, and can lose unsaved work. For native Wayland clients, it sends `SIGKILL` to the owning process and closes all windows owned by that process; an unavailable client PID returns an error. For Xwayland clients, it disconnects the owning X11 connection and destroys its windows and other X11 resources, including windows retained after the process exits. Other windows sharing that X11 connection also close; the process may continue running if it handles losing the connection.

No window ID is needed: a bare `window-kill` targets the focused window, including a focused scratchpad window. For example:

```toml
[keybinds]
"Mod+Shift+Q" = { action = "window-kill", repeat = false }
```

Use `umbriel msg window-kill` from a terminal, or add a window id to target a specific window using an ID from `umbriel windows`.

For Xwayland windows, fullscreen entered with `window-toggle-fullscreen` remains compositor-owned until an Umbriel action exits it. Fullscreen entered by the application remains client-controlled.

## Scratchpad

Scratchpads are global named holding areas that roam between outputs. [Scratchpads](scratchpad.md) covers their configuration, restoration rules, and multi-output behavior.

| Action                                            | Effect                                                      |
| ------------------------------------------------- | ----------------------------------------------------------- |
| `scratchpad-focus-next [<scratchpad>]`            | Focus the next visible scratchpad window                    |
| `scratchpad-toggle [<scratchpad>]`                | Show or hide the selected scratchpad windows                |
| `scratchpad-window-cycle [<scratchpad>]`          | Show the next scratchpad window, or hide the scratchpad     |
| `scratchpad-window-cycle-previous [<scratchpad>]` | Show the previous scratchpad window, or hide the scratchpad |
| `scratchpad-window-show-next [<scratchpad>]`      | Show only the next scratchpad window                        |
| `scratchpad-window-show-previous [<scratchpad>]`  | Show only the previous scratchpad window                    |
| `window-move-to-scratchpad [<scratchpad>]`        | Move the focused window into a scratchpad                   |
| `window-restore-from-scratchpad [<scratchpad>]`   | Return a scratchpad window to its saved workspace           |
| `window-toggle-scratchpad [<scratchpad>]`         | Move the focused window to or from a scratchpad             |

## Workspaces

Names, `--index` positions, `--create`, and `--pull` are described in [Workspace selectors](workspaces-switching.md#workspace-selectors).

| Action                                                                                    | Effect                                                     |
| ----------------------------------------------------------------------------------------- | ---------------------------------------------------------- |
| `column-move-to-workspace <name> [--create] \| --index <1-64> [--output <output>]`        | Move the focused column to the selected workspace          |
| `column-move-to-workspace-next`                                                           | Move the focused column to the next workspace              |
| `column-move-to-workspace-previous`                                                       | Move the focused column to the previous workspace          |
| `window-move-to-workspace <name> [--create] \| --index <1-64> [--output <output>]`        | Move the focused window to the selected workspace          |
| `window-move-to-workspace-next`                                                           | Move the focused window to the next workspace              |
| `window-move-to-workspace-previous`                                                       | Move the focused window to the previous workspace          |
| `window-move-to-workspace-silent <name> [--create] \| --index <1-64> [--output <output>]` | Move the focused window to the selected workspace silently |
| `window-move-to-workspace-silent-next`                                                    | Move the focused window to the next workspace silently     |
| `window-move-to-workspace-silent-previous`                                                | Move the focused window to the previous workspace silently |
| `workspace-arrange <scrolling\|dwindle\|master>`                                          | Arrange stacking windows with a temporary layout           |
| `workspace-move-down`                                                                     | Move the focused workspace down the list                   |
| `workspace-move-to-output <destination> [<name> \| --index <1-64> [--output <output>]]`   | Move the active or selected workspace to an output         |
| `workspace-move-to-output-down`                                                           | Move the workspace to the output below                     |
| `workspace-move-to-output-left`                                                           | Move the workspace to the output left                      |
| `workspace-move-to-output-next`                                                           | Move the workspace to the next output                      |
| `workspace-move-to-output-previous`                                                       | Move the workspace to the previous output                  |
| `workspace-move-to-output-right`                                                          | Move the workspace to the output right                     |
| `workspace-move-to-output-up`                                                             | Move the workspace to the output above                     |
| `workspace-move-up`                                                                       | Move the focused workspace up the list                     |
| `workspace-next`                                                                          | Switch to the next workspace on this output                |
| `workspace-previous`                                                                      | Switch to the previous workspace on this output            |
| `workspace-return-home [<name> \| --index <1-64> [--output <output>] \| --all]`           | Return a moved workspace to its home output                |
| `workspace-set-layout <scrolling\|dwindle\|master\|stacking\|toggle [mode1 mode2 ...]>`   | Set the active workspace's layout mode                     |
| `workspace-swap <name> \| --index <1-64> [--output <output>]`                             | Swap the active workspace's windows with the selected one  |
| `workspace-swap-active-output-down`                                                       | Swap active workspace windows with the output below        |
| `workspace-swap-active-output-left`                                                       | Swap active workspace windows with the output left         |
| `workspace-swap-active-output-next`                                                       | Swap active workspace windows with the next output         |
| `workspace-swap-active-output-previous`                                                   | Swap active workspace windows with the previous output     |
| `workspace-swap-active-output-right`                                                      | Swap active workspace windows with the output right        |
| `workspace-swap-active-output-up`                                                         | Swap active workspace windows with the output above        |
| `workspace-switch <name> [--create] [--pull] \| --index <1-64> [--output <output>]`       | Switch to the selected workspace                           |
| `workspace-toggle-show-desktop`                                                           | Minimize or restore the workspace's floating windows       |

## Overview

Dragging windows between previews and creating workspaces by dropping into a gap are described in [Workspace overview](workspaces-overview.md). The window spread is described in [Spread overview](spread-overview.md).

| Action                                                              | Effect                                                     |
| ------------------------------------------------------------------- | ---------------------------------------------------------- |
| `overview-close`                                                    | Close the workspace overview or window spread              |
| `overview-open [spread]`                                            | Open the workspace overview, or the window spread          |
| `overview-toggle [spread]`                                          | Open or close the workspace overview, or the window spread |
| `window-switcher-open`                                              | Open the window switcher                                   |
| `window-switcher-cycle [all\|output\|workspace\|current] [reverse]` | Step through windows in the switcher                       |
| `window-switcher-hold [all\|output\|workspace\|current] [reverse]`  | Step through windows and select on modifier release        |
| `window-switcher-close`                                             | Cancel the window switcher                                 |

## System

| Action                                                     | Effect                                                 |
| ---------------------------------------------------------- | ------------------------------------------------------ |
| `cheatsheet-close`                                         | Hide the keybind cheatsheet                            |
| `cheatsheet-open`                                          | Show the keybind cheatsheet                            |
| `cheatsheet-toggle`                                        | Show or hide the keybind cheatsheet                    |
| `config-reload`                                            | Reload the configuration file                          |
| `cursor-hide`                                              | Hide the cursor until pointer activity                 |
| `cursor-show`                                              | Show the cursor and restart its inactivity timeout     |
| `dpms-off [<output>]`                                      | Power off one output, or every output when bare        |
| `dpms-on [<output>]`                                       | Power on one output, or every output when bare         |
| `dwell-click-cancel-drag`                                  | Cancel an active dwell drag                            |
| `dwell-click-set-mode <left\|right\|middle\|double\|drag>` | Set the dwell click mode                               |
| `dwell-click-toggle`                                       | Enable or disable dwell clicking                       |
| `dwell-click-toggle-lock`                                  | Lock or unlock the current dwell click mode            |
| `effect-backdrop-cycle [<pool>] [--window <window-id>]`    | Cycle the current or named backdrop pool               |
| `effect-backdrop-reset [<window-id>]`                      | Clear runtime state and resolve configuration          |
| `effect-backdrop-set <name> [--window <window-id>]`        | Select a backdrop preset/pool, or suppress with off    |
| `effect-backdrop-toggle [<window-id>]`                     | Toggle backdrop-slot suppression                       |
| `effect-border-cycle [<pool>] [--window <window-id>]`      | Cycle the current or named border pool                 |
| `effect-border-reset [<window-id>]`                        | Clear runtime state and resolve configuration          |
| `effect-border-set <name> [--window <window-id>]`          | Select a border preset/pool, or suppress with off      |
| `effect-border-toggle [<window-id>]`                       | Toggle border-slot suppression                         |
| `effect-cursor-cycle [<pool>]`                             | Cycle the current or named cursor pool                 |
| `effect-cursor-reset`                                      | Clear runtime state and resolve configuration          |
| `effect-cursor-set <name>`                                 | Select a cursor preset/pool, or suppress with off      |
| `effect-cursor-toggle`                                     | Toggle cursor-slot suppression                         |
| `effect-screen-cycle [<pool>] [--output <output>]`         | Cycle the current or named screen pool                 |
| `effect-screen-reset [<output>]`                           | Clear runtime state and resolve configuration          |
| `effect-screen-set <name> [--output <output>]`             | Select a screen preset/pool, or suppress with off      |
| `effect-screen-toggle [<output>]`                          | Toggle screen-slot suppression                         |
| `effect-window-cycle [<pool>] [--window <window-id>]`      | Cycle the current or named window pool                 |
| `effect-window-reset [<window-id>]`                        | Clear runtime state and resolve configuration          |
| `effect-window-set <name> [--window <window-id>]`          | Select a window preset/pool, or suppress with off      |
| `effect-window-toggle [<window-id>]`                       | Toggle window-slot suppression                         |
| `keyboard-layout-next`                                     | Switch one keyboard to its next configured layout      |
| `keyboard-layout-set <index>`                              | Select a keyboard layout by its position               |
| `output-disable <output>`                                  | Remove an output from the desktop                      |
| `output-enable <output>`                                   | Add an output to the desktop                           |
| `output-sdr-white <nits> [--output <output>]`              | Set an output's live SDR reference white in cd/m2      |
| `output-toggle <output>`                                   | Add or remove an output from the desktop               |
| `session-lock`                                             | Lock the session with pollen-greeter                   |
| `session-quit [skip-confirmation]`                         | Quit the session, confirming first unless told to skip |
| `shortcuts-inhibit-toggle`                                 | Toggle shortcuts inhibition for the focused surface    |
| `submap <name>`                                            | Enter a submap layer, or leave one with 'reset'        |
| `zoom-in`                                                  | Magnify the output under the pointer one step          |
| `zoom-out`                                                 | Zoom the output under the pointer out one step         |
| `zoom-reset`                                               | Unzoom the output under the pointer                    |

## Layout differences

Column and extent actions adapt to the active layout:

| Action group      | Scrolling                                                                                               | Dwindle                                                         | Master                                  |
| ----------------- | ------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------- | --------------------------------------- |
| Column movement   | Reorders columns                                                                                        | Same as window left/right                                       | Exchanges master and stack contents     |
| Window left/right | Expels the window or stacks it into the neighboring column; moves it along its lane in a vertical strip | Moves the window into the neighboring tile                      | Moves between master and stack          |
| Consume and expel | Joins or splits columns                                                                                 | Swaps directional neighbors                                     | Moves between master and stack          |
| Primary extent    | Changes column width                                                                                    | Adjusts horizontal splits                                       | Changes master fraction                 |
| Secondary extent  | Changes a row                                                                                           | Adjusts vertical splits                                         | Changes a row                           |
| Layout scrolling  | Pans the strip                                                                                          | No effect                                                       | No effect                               |
| Master count      | No effect                                                                                               | No effect                                                       | Moves a window between master and stack |
| Toggle split      | Refused                                                                                                 | Flips the focused tile's split between side by side and stacked | Refused                                 |
| Tabs              | Tabs the focused column                                                                                 | Refused                                                         | Tabs the focused master or stack area   |

See [Layout](layout.md) for geometry, directions, and resizing behavior.

## Notes

- Output direction actions do not wrap. The `next` and `previous` variants do.
- Workspace `next`, `previous`, `move-up`, and `move-down` do not wrap.
- A whole-column move preserves order, proportions, and column extent. Between scrolling workspaces, it also preserves tab groups, their selected tabs, and individual tab-bar visibility overrides.
- Moving a multi-window column into Dwindle creates separate tiles.
- `column-focus-tab-next` and `column-focus-tab-previous` wrap unless `layout.tabs.wrap_focus` is off. In the scrolling layout a tab group is one row of its column: `window-focus-up` and `window-focus-down` step over it, and `window-move-up` and `window-move-down` take a tab out of it or a window into it. In a tabbed master area they step through its tabs without wrapping.
- Floating and pinned behavior is described in [Layout](layout.md) and [Scratchpads](scratchpad.md).
- An action unavailable in the active layout does nothing from a keybind and returns an explanatory error through `umbriel msg`.
- `spawn` supplies an activation token and records the pointer-preferred output and its active workspace. The launched application's first window opens there even if you switch workspaces while it starts. Opening on a workspace you left is silent, and explicit `default_output`, `default_workspace`, and `default_scratchpad` window rules take precedence. `focus_on_activate` controls whether an activation request focuses the window, not the recorded launch destination. Autostart commands do not receive a token or recorded placement. A `spawn` reply says nothing about the launched program, so a program that starts nothing still answers `{"ok": null}`; Umbriel records the launch in its own log, naming the command and the process it created, and [A launched program does not appear](troubleshooting.md#a-launched-program-does-not-appear) describes the queries that find a launch and whatever the program wrote.
- `spawn-floating` records the same launch and opens that first window floating, as a `default_floating = true` window rule would; a window rule that sets `default_floating` takes precedence.
- `zoom-in` and `zoom-out` scale an output by 1.25 per step, up to 16 times, and animate between steps. The view is magnified about the pointer and follows it, so the content under the pointer stays under it and clicks land where the cursor shows. The cursor is magnified too. A zoomed output stays zoomed while the pointer is on another output, behind the session lock, and while the pointer is hidden. Screencasts and screenshots show the zoom only with [`effects.in_capture`](effects.md#settings). Bind them to wheel steps for scroll zoom, for example `"Mod+Ctrl+WheelUp" = "zoom-in"` as the example configuration does. A touchpad pinch configured with `pinch = "zoom"` in [touchpad gestures](input.md#touchpad-gestures) drives the same zoom continuously, with its speed set by `pinch_multiplier`.
- `session-lock` requests a [session lock](security.md#session-locking). Success means the request was accepted. For confirmation before another action, use [`umbriel lock --json` and the `session_lock` event](ipc.md#session-lock).
- Bare `session-quit` asks for confirmation. It fails while another confirmation is open. Use `session-quit skip-confirmation` only when an immediate exit is intended.
- `workspace-arrange` applies geometry calculated by a temporary layout to eligible windows in a stacking workspace. It does not change the workspace's layout mode. The focused window is inserted first, so it becomes the master in a master arrangement. Minimized, pinned, attached, and fullscreen windows are excluded.
