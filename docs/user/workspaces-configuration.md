# Workspace configuration

## Output workspaces

The `workspaces` key of an [output](outputs.md) sets what that monitor holds:

| Value                        | The monitor holds                                                                   |
| ---------------------------- | ----------------------------------------------------------------------------------- |
| `"dynamic"` (default)        | Positions that grow and shrink, always ending in an empty workspace                 |
| A number, such as `4`        | That many positions, always present                                                 |
| A list, such as `["1", "2"]` | Those named workspaces, homed on this monitor, in that order; works like `"global"` |
| `"global"`                   | Only named workspaces, taking a free number when it needs one                       |

See [Workspace setups](workspaces-setups.md) for complete examples.

### Dynamic

A dynamic monitor keeps an empty workspace at the end and adds another when that one gains a window. Empty workspaces you leave are removed again. `min_workspaces` sets a floor, not a maximum, for each monitor separately:

```toml
[output.eDP-1]
min_workspaces = 10

[output.DP-1]
min_workspaces = 10
```

Other dynamic outputs, including newly connected monitors, default to `1` unless their own output section sets a minimum. There is no global minimum setting or wildcard output selector. The minimum keeps a count, not fixed workspaces: positions shift as empty workspaces are removed. `workspaces = 10` instead gives a fixed inventory without dynamic growth.

Closing the last window keeps the current workspace active; it is removed after you leave it and the switch animation finishes. A workspace reserved for an application that is still starting is hidden from the list after you leave it, and comes back when the application's window opens there. Set `empty_above = true` under [`[workspaces]`](workspaces.md#global-workspace-settings) to also keep an empty workspace at the beginning.

Workspaces on a dynamic or fixed-count monitor are labelled with their position, the number `--index` selects. If a named workspace on the same monitor already uses that number as its name, the label moves to the next free number, so a monitor never shows a label twice.

### Global

A `"global"` monitor, or one with a list, never holds an unnamed workspace. When it has no workspace of its own, at startup or after its last one moves away, it takes the lowest number no other workspace uses and drops it again once another workspace arrives while it is still empty. An unnamed workspace that moves onto it, or remains after a reload switches modes, also takes a free number.

## Named workspaces

A `[[workspace]]` entry with `name` declares one named workspace for the whole session:

```toml
[[workspace]]
name = "chat"
home_output = "DP-2"
layout.mode = "master"

[[workspace]]
name = "gaming"
home_output = "DP-1"
persistent = false
order = 10
layout.mode = "dwindle"
```

- `home_output` sets the [home monitor](workspaces-moving.md#home-monitors), by connector or monitor identity. Without it, the workspace has no home monitor; it is still one workspace, not a copy on every monitor.
- `persistent = true` (the default) keeps the workspace when it is empty. With `persistent = false`, it is created when you switch to it or a window rule sends a window there, and removed once it is empty and you leave it.
- `order` sets its place in a monitor's list. Without it, workspaces follow the order they are declared in.

Names are case-sensitive. A name listed by two outputs, or declared twice, is a configuration error. `output` is only for `index` rules. A name in an output's `workspaces` list can also have a `[[workspace]]` entry, to add a layout or change `persistent` or `order`.

## Hide a workspace from screenshots

```toml
[[workspace]]
name = "private"
block_capture = true

# Or protect position 3 on one output:
[[workspace]]
index = 3
output = "DP-1"
block_capture = true
```

`block_capture` excludes every window belonging to the workspace from screenshots and recordings, including its dialogs and overview previews. Windows stay visible locally; output captures show what is underneath. Existing direct window shares stop when their window becomes protected.

Protection follows windows entering and leaving, workspace position changes, output transfers, and configuration reloads. Names identify a workspace across outputs; positions identify its current place on an output and can change as dynamic workspaces disappear. After output loss, workspaces retain their original output and position for privacy matching while parked on another output or waiting for one. Returning home or moving a workspace to another output re-evaluates its current position.

Any matching workspace rule with `block_capture = true` protects the workspace. Neither another workspace rule nor a window rule setting `block_capture = false` overrides that protection. Window-level protection still applies after a window leaves. Scratchpads have their own window rules; output-wide layers such as notifications use [layer rules](layer-rules.md#hide-a-layer-from-screenshots).

## Per-workspace layout

`[[workspace]]` entries set layout options for a named workspace (`name`) or for a position (`index`):

```toml
[[workspace]]
name = "chat"
layout.scrolling.center_focused = "always"

[[workspace]]
index = 4
output = "DP-1"
layout.gap = 0
layout.struts.top = 24
```

An `index` rule applies to whichever workspace is at that position, optionally only on `output`. It never creates a workspace.

### How settings are combined

Settings apply from least to most specific:

1. Global `[layout]`.
2. The output's `layout.mode`, `layout.scrolling.default_extent_fraction`, and `layout.scrolling.underfull_strip_align`. A named workspace with a home monitor takes these from its home monitor wherever it is, so moving it never changes its layout.
3. Matching `[[workspace]]` rules by `name` and by `index` without `output`, together in declaration order.
4. Matching `[[workspace]]` rules by `index` with `output`, in declaration order.

Later values replace earlier ones, so a named workspace that also matches an index rule without `output` takes fields both set from whichever rule is declared later. Strut edges are resolved independently, so a rule can override only `layout.struts.top`. `workspace-set-layout` changes the current workspace's layout at runtime.

### Available fields

| Key                                          | Description                                                                                                                                                    |
| -------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `name`                                       | Declare a named workspace.                                                                                                                                     |
| `home_output`                                | Home monitor of a named workspace, by connector or monitor identity.                                                                                           |
| `persistent`                                 | Keep a named workspace when it is empty (`true` by default).                                                                                                   |
| `order`                                      | Place of a named workspace in a monitor's list.                                                                                                                |
| `index`                                      | Select a current one-based position from 1 to 64.                                                                                                              |
| `output`                                     | Restrict an `index` rule to a connector or monitor name.                                                                                                       |
| `block_capture`                              | Exclude all windows on matching workspaces from capture; defaults to `false`.                                                                                  |
| `layout.mode`                                | Use `"scrolling"`, `"dwindle"`, `"master"`, or `"stacking"`.                                                                                                   |
| `layout.gap`                                 | Set the window gap.                                                                                                                                            |
| `layout.struts.{left,right,top,bottom}`      | Reserve signed logical pixels at each edge.                                                                                                                    |
| `layout.extent_presets`                      | Set extent-cycle fractions.                                                                                                                                    |
| `layout.new_floating_placement`              | Choose where floating windows open. See [Opening floating windows](layout.md#opening-floating-windows).                                                        |
| `layout.new_exits_fullscreen`                | Choose which arriving windows exit fullscreen; see [Leaving fullscreen](layout.md#leaving-fullscreen).                                                         |
| `layout.client_maximize`                     | Choose `"column"` or `"edges"` for a tiled or stacking window's own maximize request; see [Maximize and fullscreen](window-states.md#maximize-and-fullscreen). |
| `layout.stacking.drop_zones`                 | Enable edge and corner drag previews and placement in stacking; defaults to `true`.                                                                            |
| `layout.stacking.drop_zone_actions.*`        | Choose `"region"`, `"maximize"`, `"edges"`, or `"none"` for what each drop zone does with a dropped window; defaults to `"region"`.                            |
| `layout.scrolling.default_extent_fraction`   | Set the initial scrolling-column extent.                                                                                                                       |
| `layout.scrolling.underfull_strip_align`     | Place a narrower strip at `"left"`, `"right"`, `"top"`, `"bottom"`, or `"center"`. Takes precedence over `center_underfull_strip` in this rule.                |
| `layout.scrolling.center_underfull_strip`    | Center an underfull strip or align it to the leading edge.                                                                                                     |
| `layout.scrolling.center_focused`            | Control when focus changes center a column.                                                                                                                    |
| `layout.scrolling.center_on_overview_select` | Center the column picked in the overview.                                                                                                                      |
| `layout.master.position`                     | Place the master area left, right, or center.                                                                                                                  |
| `layout.master.default_width_fraction`       | Set the master-area fraction.                                                                                                                                  |
| `layout.master.new_on_top`                   | Place new stack windows at the top or bottom.                                                                                                                  |
| `layout.master.new_becomes_master`           | Give the master slot to new windows.                                                                                                                           |
| `layout.dwindle.preserve_split`              | Keep split directions fixed.                                                                                                                                   |
| `layout.dwindle.new_toward_cursor`           | Open new windows on the pointer's side of the split.                                                                                                           |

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

## Reloading

Workspace changes apply on a valid configuration reload, without recreating existing workspaces. Changing `home_output`, `persistent`, or `order` updates them in place. Removing a declared workspace that still has windows keeps it until it is empty and you leave it. Switching a monitor to `"dynamic"` keeps its active and occupied workspaces, then adds the empty one at the end.
