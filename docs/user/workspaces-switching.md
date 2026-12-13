# Switching workspaces

## Workspace selectors

Actions such as `workspace-switch`, `window-move-to-workspace`, and `column-move-to-workspace` pick a workspace in one of two ways:

| Form                             | Picks                                                          | Example                                       |
| -------------------------------- | -------------------------------------------------------------- | --------------------------------------------- |
| `<name>`                         | The named workspace with that name, on whichever monitor it is | `workspace-switch chat`, `workspace-switch 4` |
| `--index <1-64>`                 | That position on the monitor under the pointer                 | `workspace-switch --index 2`                  |
| `--index <1-64> --output <name>` | That position on the given monitor                             | `workspace-switch --index 2 --output DP-2`    |

A bare number is always a name. On a dynamic or fixed-count monitor, the numbers you see are positions, so bind them with `--index`; `workspace-switch 2` there fails with `unknown workspace: 2` unless a workspace is named `2`. A position past the end selects the last workspace.

Switching to a declared `persistent = false` workspace creates it on its home monitor, or on the monitor under the pointer when it has none or that monitor is off.

## Create a workspace when you first use it

`--create` creates a named workspace that does not exist yet, on the monitor under the pointer:

```toml
[keybinds]
"Mod+1" = "workspace-switch 1 --create"
"Mod+Shift+1" = "window-move-to-workspace 1 --create"
```

A created workspace disappears once it is empty and you leave it. Without `--create`, switching to a name that does not exist fails.

## Bring a workspace to this monitor

By default, switching to a named workspace on another monitor moves focus to that monitor. `--pull` instead moves the workspace to the monitor you are on and shows it there:

```toml
[keybinds]
"Mod+M" = "workspace-switch music --pull"
```

Only that workspace moves. The monitor you are on keeps its own workspaces, and the other monitor shows the workspace it showed before. To pull on every switch, set `cross_output_switch = "pull"` under [`[workspaces]`](workspaces.md#global-workspace-settings); this applies to every `workspace-switch` by name, including from `umbriel msg` and panels. `--pull` and the setting affect only `workspace-switch`: window and column moves send the window to the workspace wherever it is.

## Go back

- `workspace-focus-last` returns to the workspace you were on before, even on another monitor.
- With `back_and_forth = true` under `[workspaces]`, switching to the workspace you are already on returns to the previous one.
- `workspace-next` and `workspace-previous` step through the current monitor's list. With `cyclic_workspaces = true` on an [output](outputs.md#cyclic-workspaces), they wrap around.

## Moving windows

`window-move-to-workspace` moves the focused window and follows it; `window-move-to-workspace-silent` moves it and stays. Both also work on a focused scratchpad window: they remove it from the scratchpad and restore its saved tiled or floating state on the destination workspace. See [Moving scratchpad windows](scratchpad.md#moving-scratchpad-windows).

A [window rule](window-rules-placement.md#open-on-a-workspace-or-output) opens windows on a workspace: `default_workspace = "chat"` names a workspace, and `default_workspace = 2` is a position. A rule never opens a window on a monitor that is turned off; it uses the active workspace of a monitor that is on instead.
