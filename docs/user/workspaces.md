# Workspaces

Each monitor shows one workspace at a time and can hold up to 64. Umbriel has two kinds of workspace, and every setup is a mix of them:

- **Numbered by position.** Each monitor has its own list, counted from 1. `workspace-switch --index 2` goes to the second workspace on the monitor you are on. Both monitors can have a workspace 2.
- **Named.** A named workspace, such as `chat` or `"4"`, exists once across all monitors. `workspace-switch chat` goes to it wherever it is. Moving it to another monitor moves the one workspace; nothing is left behind.

The `workspaces` key of each [output](outputs.md) picks which kind that monitor holds.

For a minimum number of workspaces on each monitor with dynamic growth, see [Per-monitor workspace counts](workspaces-configuration.md#per-monitor-workspace-counts). Named workspace declarations create one workspace per name across the session.

## Pick a setup

| Setup                                                                                 | Each monitor has                                                     | Keybinds use          | Good for                                                     |
| ------------------------------------------------------------------------------------- | -------------------------------------------------------------------- | --------------------- | ------------------------------------------------------------ |
| [Dynamic](workspaces-setups.md#dynamic) (default)                                     | A list that grows as you use it, always ending in an empty workspace | `--index N`           | Getting started; each monitor keeps its own workspaces       |
| [Fixed count](workspaces-setups.md#fixed-count)                                       | A set number of workspaces that never change                         | `--index N`           | Muscle memory for "this monitor has 4 workspaces"            |
| [Named](workspaces-setups.md#named)                                                   | Its own list of named workspaces, like `1`–`4` and `5`–`6`           | `N` or a name         | Numbers that reach the same workspace from any monitor       |
| [Global numbers](workspaces-setups.md#global-numbers)                                 | Numbers shared by all monitors, created when you first use them      | `N --create`          | One list of workspaces for the whole desk, created on demand |
| [Global numbers that follow you](workspaces-setups.md#global-numbers-that-follow-you) | The same, but a workspace comes to the monitor you are on            | `N --create`          | Bringing any workspace to the screen you are looking at      |
| [Mixed](workspaces-setups.md#mixed)                                                   | A dynamic list on one monitor, named workspaces on the other         | `--index N` and names | A main monitor for work, a side monitor for chat and music   |

Each setup on that page has a configuration and keybinds to copy.

## Learn more

- [Switching](workspaces-switching.md): how a keybind picks a workspace, `--create`, `--pull`, and going back.
- [Moving between monitors](workspaces-moving.md): moving a workspace, home monitors, and unplugging a monitor.
- [Configuration](workspaces-configuration.md): every `[[workspace]]` field, per-workspace layouts, and the workspace axis.
- [Workspace overview](workspaces-overview.md): see and rearrange every workspace at once.
- [Spread overview](spread-overview.md): pick any window from one grid of every workspace.
- [Scratchpads](scratchpad.md): workspaces that open over the current one when you call them up.

## Global workspace settings

```toml
[workspaces]
back_and_forth = true
empty_above = false
cross_output_switch = "focus"
```

| Key                   | Default   | Description                                                                                                                        |
| --------------------- | --------- | ---------------------------------------------------------------------------------------------------------------------------------- |
| `back_and_forth`      | `false`   | Selecting the active workspace returns to the previous one.                                                                        |
| `empty_above`         | `false`   | Keep a leading empty workspace on dynamic outputs.                                                                                 |
| `cross_output_switch` | `"focus"` | Switching to a named workspace on another monitor: `"focus"` moves focus there; `"pull"` moves the workspace onto the current one. |

`min_workspaces` is a [per-output setting](outputs.md#workspaces), not a global workspace setting. Newly connected monitors without a matching output section use its default of `1`.

## Inspect workspace state

Run `umbriel workspaces` to list workspaces and their effective layout:

```text
* DP-1: 1 [scrolling] (focused)
  DP-1: 2 [dwindle]
* DP-2: chat [master]
```

Use `umbriel workspaces --json` for scripts. Each entry includes its `id` (`ws-<n>`), display `name`, one-based `index`, current `output`, `home_output` (or `null`), `persistent`, active and focused states, and effective `layout`. The `id` never changes, even when the workspace moves to another monitor, so read `output` for the monitor it is on now.
