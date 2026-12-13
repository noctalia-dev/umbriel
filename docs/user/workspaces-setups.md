# Workspace setups

Each setup below is a complete starting point for two monitors, `DP-1` and `DP-2`. Run `umbriel outputs` to find your own connector names, then copy the configuration and keybinds. Only `Mod+1` and `Mod+2` are shown; repeat the pattern for the numbers you use.

`Mod+N` switches to a workspace, and `Mod+Shift+N` moves the focused window there.

## Dynamic

The default. Each monitor keeps its own list, and an empty workspace always waits at the end.

```toml
[output.DP-1]
workspaces = "dynamic"
min_workspaces = 2

[output.DP-2]
workspaces = "dynamic"

[keybinds]
"Mod+1" = "workspace-switch --index 1"
"Mod+2" = "workspace-switch --index 2"
"Mod+Shift+1" = "window-move-to-workspace --index 1"
"Mod+Shift+2" = "window-move-to-workspace --index 2"
```

What you see:

- Opening a window on the empty workspace at the end adds a new empty one after it.
- Empty anonymous workspaces you leave can disappear while the inventory stays at or above its minimum, and the ones after them move up a number.
- `Mod+1` goes to the first workspace of the monitor under the pointer. Each monitor counts on its own, so both can show a `1`.
- `min_workspaces` keeps at least that many workspaces, empty or not.

The `workspaces = "dynamic"` lines can be left out because that mode is the default. Keep `[output.DP-1]` and `min_workspaces = 2` to retain its minimum of two; `DP-2` uses the default minimum of one. These are also Umbriel's built-in keybinds.

### Apply a minimum to connected monitors

`min_workspaces` is per-output. There is no global minimum or wildcard output selector, so a monitor with no matching configuration starts with the default minimum of one. A script can apply [runtime overrides](configuration.md#runtime-overrides) after a monitor connects.

For dynamic outputs configured by connector name, save this as `~/.config/umbriel/workspace-minimum.sh`. It requires Bash, `jq`, and `umbriel` in the session's `PATH`:

```bash
#!/usr/bin/env bash
set -euo pipefail

umbriel outputs --json |
  jq -r '.[] | select(.enabled) | .name | @json' |
  while IFS= read -r output; do
    umbriel config set "output.${output}.min_workspaces" 10
  done
```

Add this binding to your existing `[keybinds]` section:

```toml
[keybinds]
"Mod+Shift+W" = "spawn bash ~/.config/umbriel/workspace-minimum.sh"
```

Press it after connecting a monitor or starting a new session. Each enabled output gets a minimum of ten workspaces and can still grow dynamically. Overrides apply immediately, survive configuration reloads, and expire when Umbriel exits. The binding runs only when pressed and sets workspace counts; named workspaces remain globally unique.

Monitor-identity sections take precedence over connector sections; adapt the script to target those existing sections if you use them. Outputs with fixed-count, named-list, or global inventories reject an explicit `min_workspaces` setting. To remove a connector's override, run `umbriel config unset 'output."DP-1".min_workspaces'`, substituting its name.

## Fixed count

Each monitor has a set number of workspaces that never appear or disappear.

```toml
[output.DP-1]
workspaces = 4

[output.DP-2]
workspaces = 2

[keybinds]
"Mod+1" = "workspace-switch --index 1"
"Mod+2" = "workspace-switch --index 2"
"Mod+Shift+1" = "window-move-to-workspace --index 1"
"Mod+Shift+2" = "window-move-to-workspace --index 2"
```

What you see:

- `DP-1` always shows 4 workspaces and `DP-2` always shows 2, empty or not.
- `Mod+4` on `DP-2` goes to its last workspace, number 2.

## Named

Each monitor has its own list of names, and every name exists once. Numbers work like names, so `Mod+5` reaches workspace `5` from either monitor.

```toml
[output.DP-1]
workspaces = ["1", "2", "3", "4"]

[output.DP-2]
workspaces = ["5", "6"]

# A workspace that exists only while something is on it.
[[workspace]]
name = "gaming"
home_output = "DP-1"
persistent = false

[[window_rule]]
match.app_id = "^steam_app_"
default_workspace = "gaming"

[keybinds]
"Mod+1" = "workspace-switch 1"
"Mod+5" = "workspace-switch 5"
"Mod+Shift+1" = "window-move-to-workspace 1"
"Mod+Shift+5" = "window-move-to-workspace 5"
"Mod+G" = "workspace-switch gaming"
"Mod+Ctrl+Right" = "workspace-move-to-output-right"
"Mod+H" = "workspace-return-home"
```

What you see:

- Pressing `Mod+5` on `DP-1` moves focus to `DP-2` and shows `5` there.
- `Mod+Ctrl+Right` moves the whole workspace, windows included, to `DP-2`. `DP-1` does not get a second copy, and the workspace takes its place in the list: moving `2` gives `DP-2` the list `2 5 6`.
- `Mod+H` sends the active workspace back to the monitor that lists it.
- `gaming` appears when a game opens or you press `Mod+G`, and disappears once it is empty and you leave it.

A list on an output is a shortcut: each name becomes a named workspace whose home is that output. Declare a name with `[[workspace]]` instead to give it a layout or `persistent = false`. See [Configuration](workspaces-configuration.md).

## Global numbers

Every monitor shares one set of numbers. A number exists once, and it is created the first time you go to it.

```toml
[output.DP-1]
workspaces = "global"

[output.DP-2]
workspaces = "global"

[keybinds]
"Mod+1" = "workspace-switch 1 --create"
"Mod+2" = "workspace-switch 2 --create"
"Mod+Shift+1" = "window-move-to-workspace 1 --create"
"Mod+Shift+2" = "window-move-to-workspace 2 --create"
```

What you see:

- Each monitor starts on a different free number, such as `1` on one and `2` on the other.
- `Mod+3` creates workspace `3` on the monitor under the pointer. Pressed again from the other monitor, it moves focus to the monitor that has `3`.
- A workspace keeps its number for as long as it exists. An empty workspace you leave disappears, and its number is free again.
- A monitor with nothing left on it shows the lowest free number.

## Global numbers that follow you

The same as [global numbers](#global-numbers), but switching to a workspace on the other monitor brings it to the monitor you are on.

```toml
[workspaces]
cross_output_switch = "pull"

[output.DP-1]
workspaces = "global"

[output.DP-2]
workspaces = "global"

[keybinds]
"Mod+1" = "workspace-switch 1 --create"
"Mod+2" = "workspace-switch 2 --create"
"Mod+Shift+1" = "window-move-to-workspace 1 --create"
"Mod+Shift+2" = "window-move-to-workspace 2 --create"
```

What you see:

- `Mod+2` while `2` is on the other monitor moves `2` to this monitor and shows it.
- Only `2` moves. The other monitor goes back to the workspace it showed before.

To pull only with some keys, leave `cross_output_switch` at `"focus"` and add `--pull` to those binds. See [Switching](workspaces-switching.md#bring-a-workspace-to-this-monitor).

## Mixed

A dynamic list on the main monitor, and named workspaces on the side monitor.

```toml
[output.DP-1]
workspaces = "dynamic"

[output.DP-2]
workspaces = ["chat", "music"]
layout.mode = "master"

[keybinds]
"Mod+1" = "workspace-switch --index 1 --output DP-1"
"Mod+2" = "workspace-switch --index 2 --output DP-1"
"Mod+Shift+1" = "window-move-to-workspace --index 1 --output DP-1"
"Mod+Shift+2" = "window-move-to-workspace --index 2 --output DP-1"
"Mod+C" = "workspace-switch chat"
"Mod+M" = "workspace-switch music --pull"
```

What you see:

- `DP-1` behaves like [Dynamic](#dynamic). `--output DP-1` makes `Mod+1` reach its first workspace from either monitor.
- `Mod+C` moves focus to `chat` on `DP-2`.
- `Mod+M` brings `music` to the monitor you are on. Pressed on `DP-2` again, it brings it back. `chat` and `DP-1`'s own workspaces stay where they are.
- `music` keeps the master layout of `DP-2`, its home monitor, even while it is on `DP-1`.

## Unplugging a monitor

In every setup, unplugging a monitor or turning it off in the configuration moves its workspaces, windows included, to a remaining monitor. They return when the monitor comes back. See [Moving between monitors](workspaces-moving.md#unplugging-a-monitor).
