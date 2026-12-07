# Workspaces

Every output runs a strip of workspaces, and named workspaces have a single global identity across the whole session. Choose an output strip mode (`"dynamic"`, `"manual"`, or a fixed count), then declare named workspaces with optional home outputs and layout rules.

## Choose a workspace model

### Dynamic workspaces

Omit `workspaces` or set it to `"dynamic"`:

```toml
[output.DP-1]
workspaces = "dynamic"
min_workspaces = 3
```

A dynamic output keeps an empty anonymous workspace at the end and creates another when that workspace gains a window. Empty inactive anonymous workspaces are removed again. `min_workspaces` sets a floor, not a maximum.

Closing the last window keeps the current workspace active. Cleanup runs after you leave it and the workspace transition finishes. A client that keeps its closed toplevel alive does not prevent normal empty-workspace cleanup.

An empty anonymous workspace reserved for an application that is still starting disappears from the visible list after you leave it. Umbriel retains its destination privately and restores the workspace when the application's toplevel claims it. An unused startup token does not leave a selectable empty workspace behind.

Set `empty_above = true` under the global [`[workspaces]`](#global-workspace-settings) section to keep an additional empty workspace at the beginning.

### Global named workspaces

A name-based `[[workspace]]` entry declares one globally unique workspace across the session:

```toml
[[workspace]]
name = "CHAT"
layout.mode = "master"

[[workspace]]
name = "GAMING"
home_output = "DP-1"
persistent = false
order = 10
layout.mode = "dwindle"
```

Names are case-sensitive and unique across all outputs; declaring the same name twice is a config error.

- `home_output` sets the preferred connector or monitor identity where the workspace lives at startup and returns to on `workspace-return-home` or reconnect. Omit it for an unhomed workspace.
- `persistent = true` (default) keeps the workspace alive even when empty and inactive. `persistent = false` materializes the workspace on demand (when switched to or targeted by a window rule) and prunes it once empty and inactive.
- `order` sets its canonical sort rank when placed or moved between outputs. Unset entries follow declaration order.

Each output supports up to 64 workspaces. Anonymous workspaces on a dynamic output skip any display number already claimed by a live or declared named workspace in the session, so labels never collide.

### Static and manual workspaces

Use `"manual"` for an output with no automatic anonymous strip, an integer for a fixed count of anonymous slots, or a string array as shorthand for `"manual"` plus persistent global declarations homed to that output:

```toml
[output.DP-1]
workspaces = 5

[output.DP-2]
workspaces = ["1", "2", "3"]

[output.DP-3]
workspaces = "manual"
```

A count creates anonymous positional slots. A string array sets the output to `"manual"` and declares each name globally with `home_output` set to that output in the listed order.

### Change workspaces on reload

Workspace changes apply on a valid configuration reload. Umbriel updates declared metadata (`home_output`, `persistent`, `order`) in place without recreating workspaces. Removing a declared workspace while it still has windows demotes it to a non-persistent runtime workspace so it survives until emptied and left.

Changing to a dynamic model keeps active and populated workspaces, then restores the required empty workspace.

## Workspace axis

Set the workspace arrangement per output:

```toml
[output.DP-1]
workspace_axis = "horizontal"
```

| Value          | Behavior                                                             |
| -------------- | -------------------------------------------------------------------- |
| `"vertical"`   | Workspaces stack top to bottom; scrolling layouts run left to right. |
| `"horizontal"` | Workspaces sit side by side; scrolling layouts run top to bottom.    |

By default, a three-finger swipe along the axis changes workspaces. A swipe across it moves the scrolling strip. The overview follows the same arrangement. See [touchpad gestures](input.md#touchpad-gestures).

## Workspace selectors

Actions such as `workspace-switch`, `window-move-to-workspace`, and `column-move-to-workspace` use two disjoint forms:

- `<name>` selects a workspace by its global name (including all-digit names like `1` or `4`).
  - `--create` creates an undeclared runtime named workspace (`persistent = false`) on the focused output if it does not exist yet.
  - `--pull` (on `workspace-switch`) pulls a named workspace from another output onto the focused output, or swaps active workspaces if it is currently active there.
- `--index <1-64> [--output <output>]` selects a one-based position on the focused output (or on `<output>`).

```text
workspace-switch 4
workspace-switch 4 --create
workspace-switch CHAT --pull
workspace-switch --index 2
workspace-switch --index 2 --output DP-2
```

On a dynamic output, `--index` beyond the current count clamps to the last workspace. Switching to a declared `persistent = false` workspace materializes it on its `home_output` (or the focused output if unhomed or offline) without needing `--create`.

Window move bindings also work on a focused scratchpad window: they remove it from the scratchpad and restore its saved tiled or floating state on the destination workspace. Silent variants keep the current workspace active. See [Moving scratchpad windows](scratchpad.md#moving-scratchpad-windows).

`workspace-focus-last` returns to the previously focused workspace across outputs.

## Moving a workspace between outputs

`workspace-move-to-output-next` and `workspace-move-to-output-previous` move the active workspace through the same output order as `output-focus-next` and `output-focus-previous`, wrapping at either end. The `left`, `right`, `up`, and `down` variants select an adjacent output.

`workspace-move-to-output <destination> [<name> | --index <1-64> [--output <output>]]` selects the destination by connector or monitor identity, or uses `current` for the pointer-preferred output. Omit the workspace to move the active one.

```sh
umbriel msg workspace-move-to-output DP-2
umbriel msg workspace-move-to-output DP-2 WEB
umbriel msg workspace-move-to-output current --index 2 --output DP-1
```

`workspace-return-home [<name> | --index <1-64> [--output <output>] | --all]` returns the active, selected, or all moved workspaces to their configured `home_output` in canonical order.

Moving an inactive workspace leaves its source output's active workspace selected. Moving a workspace to its existing output succeeds without changing selection or order. Unknown, disabled, or ambiguous destination outputs are rejected.

Because named workspaces exist once per session, moving a named workspace never leaves a duplicate behind on its source output. The workspace keeps its immutable `id`, `name`, `home_output`, layout, and windows (including floating windows), and inserts at its canonical `order` on the destination. Pinned windows stay on their output. An output whose last workspace leaves receives a temporary fallback workspace.

## Inspect workspace state

Run `umbriel workspaces` to list workspaces and their effective layout:

```text
* DP-1: 1 [scrolling] (focused)
  DP-1: 2 [dwindle]
* DP-2: WEB [master]
```

Use `umbriel workspaces --json` for scripts. Each entry includes its immutable `id` (`ws-<n>`), display `name`, one-based `index`, current `output`, `home_output` (or `null`), `persistent`, active and focused states, and effective `layout`. Because `id` never changes across moves or hotplug, scripts should read `output` for the current monitor.

## Global workspace settings

```toml
[workspaces]
back_and_forth = true
empty_above = false
cross_output_switch = "focus"
```

| Key                   | Default   | Description                                                                                              |
| --------------------- | --------- | -------------------------------------------------------------------------------------------------------- |
| `back_and_forth`      | `false`   | Selecting the active workspace returns to the previous one.                                              |
| `empty_above`         | `false`   | Keep a leading empty workspace on dynamic outputs.                                                       |
| `cross_output_switch` | `"focus"` | `"focus"` focuses the output holding a named workspace; `"pull"` pulls or swaps it onto the current one. |

## Workspace rules

`[[workspace]]` entries declare a global named workspace (`name`) or customize a positional slot (`index`):

```toml
[[workspace]]
name = "VIDEO"
home_output = "DP-2"
layout.mode = "dwindle"
layout.gap = 4
```

`name` rules take `home_output`, `persistent`, and `order`. `index` rules take optional `output` and apply to whichever workspace currently occupies that position on the matching output.

### How settings are combined

Settings apply from least to most specific:

1. Global `[layout]`
2. Matching output layout defaults (`layout.mode`, `layout.scrolling.default_extent_fraction`). A named workspace with a `home_output` takes them from its home output wherever it currently is, so moves, evacuation, and reconnects never change its layout.
3. Matching workspace rule by `name`
4. Matching workspace rule by `index` (without `output`, then with `output`)

Later values replace earlier ones. Strut edges are resolved independently, so a rule can override only `layout.struts.top`.

### Available fields

| Key                                          | Description                                                                                                                                                    |
| -------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `name`                                       | Declare a globally unique named workspace.                                                                                                                     |
| `home_output`                                | Preferred connector or monitor identity for a named workspace.                                                                                                 |
| `persistent`                                 | Keep a named workspace alive when empty and inactive (`true` by default).                                                                                      |
| `order`                                      | Canonical sort rank for a named workspace.                                                                                                                     |
| `index`                                      | Select a current one-based position from 1 to 64.                                                                                                              |
| `output`                                     | Restrict an `index` rule to a connector or monitor name.                                                                                                       |
| `layout.mode`                                | Use `"scrolling"`, `"dwindle"`, `"master"`, or `"stacking"`.                                                                                                   |
| `layout.gap`                                 | Set the window gap.                                                                                                                                            |
| `layout.struts.{left,right,top,bottom}`      | Reserve signed logical pixels at each edge.                                                                                                                    |
| `layout.extent_presets`                      | Set extent-cycle fractions.                                                                                                                                    |
| `layout.new_exits_fullscreen`                | Choose which arriving windows exit fullscreen; see [Leaving fullscreen](layout.md#leaving-fullscreen).                                                         |
| `layout.client_maximize`                     | Choose `"column"` or `"edges"` for a tiled or stacking window's own maximize request; see [Maximize and fullscreen](window-states.md#maximize-and-fullscreen). |
| `layout.stacking.drop_zones`                 | Enable edge and corner drag previews and placement in stacking; defaults to `true`.                                                                            |
| `layout.stacking.drop_zone_actions.*`        | Choose `"region"`, `"maximize"`, or `"none"` for what each drop zone does with a dropped window; defaults to `"region"`.                                       |
| `layout.scrolling.default_extent_fraction`   | Set the initial scrolling-column extent.                                                                                                                       |
| `layout.scrolling.center_underfull_strip`    | Center or start-align an underfull strip.                                                                                                                      |
| `layout.scrolling.center_focused`            | Control when focus changes center a column.                                                                                                                    |
| `layout.scrolling.center_on_overview_select` | Center the column picked in the overview.                                                                                                                      |
| `layout.master.position`                     | Place the master area left, right, or center.                                                                                                                  |
| `layout.master.default_width_fraction`       | Set the master-area fraction.                                                                                                                                  |
| `layout.master.new_on_top`                   | Place new stack windows at the top or bottom.                                                                                                                  |
| `layout.master.new_becomes_master`           | Give the master slot to new windows.                                                                                                                           |
| `layout.dwindle.preserve_split`              | Keep split directions fixed.                                                                                                                                   |
| `layout.dwindle.new_toward_cursor`           | Open new windows on the pointer's side of the split.                                                                                                           |

### Examples

```toml
[[workspace]]
name = "CHAT"
home_output = "HDMI-A-1"
layout.mode = "scrolling"
layout.scrolling.center_focused = "always"

[[workspace]]
name = "GAMING"
home_output = "DP-1"
persistent = false
order = 10
layout.mode = "dwindle"

[[workspace]]
index = 4
output = "DP-1"
layout.gap = 0
layout.struts.top = 24
layout.scrolling.default_extent_fraction = 0.667
```
