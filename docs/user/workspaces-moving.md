# Moving workspaces between monitors

A workspace moves with all its windows, its layout, and its name. A named workspace exists once, so moving it never leaves a copy behind or clashes with a name on the destination.

## Move a workspace

| Action                                                        | Moves                                                          |
| ------------------------------------------------------------- | -------------------------------------------------------------- |
| `workspace-move-to-output-next`, `-previous`                  | The active workspace, in the same order as `output-focus-next` |
| `workspace-move-to-output-left`, `-right`, `-up`, `-down`     | The active workspace, to the adjacent monitor                  |
| `workspace-move-to-output <monitor> [<name>]`                 | The named or active workspace, to `<monitor>` or `current`     |
| `workspace-move-to-output <monitor> --index N [--output <o>]` | The workspace at a position, to `<monitor>`                    |

```sh
umbriel msg workspace-move-to-output DP-2
umbriel msg workspace-move-to-output DP-2 chat
umbriel msg workspace-move-to-output current --index 2 --output DP-1
```

- A named workspace takes its place in the destination's list by declaration order, or by its `order` field. Moving `2` onto a monitor holding `1 3` gives `1 2 3`, not `1 3 2`.
- Moving the active workspace leaves the source monitor showing the workspace it showed before. Moving an inactive one leaves the source as it was.
- A monitor whose last workspace leaves gets an empty one in its place.
- Pinned windows stay on their monitor.
- `workspace-switch <name> --pull` moves a workspace to the monitor you are on in one step. See [Switching](workspaces-switching.md#bring-a-workspace-to-this-monitor).

## Home monitors

A named workspace can have a home monitor: the monitor whose `workspaces` list names it, or its `home_output`:

```toml
[[workspace]]
name = "chat"
home_output = "DP-2"
```

- The workspace starts on its home monitor. If that monitor is not connected yet, it starts on another one and moves home when the monitor appears.
- `workspace-return-home` sends the active workspace home. `workspace-return-home chat` sends one by name, and `workspace-return-home --all` sends every moved workspace home.
- The workspace keeps its home monitor's `layout.mode`, wherever it is.

`home_output` accepts a connector name or a monitor identity from `umbriel outputs`.

## Unplugging a monitor

When a monitor is unplugged or disabled in the configuration, its workspaces move to a remaining monitor with their windows and layouts. Named workspaces keep their names, so name keybinds still reach them. When the monitor returns, they move back, unless you moved them yourself in the meantime.

A monitor turned off with `dpms-off` keeps its workspaces. Switching to one of them by name selects it on the dark monitor, which stays off until `dpms-on`, and window rules open new windows on a monitor that is on instead.

[Outputs](outputs.md) describes the details: which monitor receives the workspaces, what happens when every monitor is full, and how layouts are restored.
