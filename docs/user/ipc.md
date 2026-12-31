# IPC

Umbriel exposes a local UNIX socket for queries, actions, and event subscriptions. Most users should use the `umbriel` command rather than connect to the socket directly.

`UMBRIEL_SOCKET` contains the socket path. Without it, use `$XDG_RUNTIME_DIR/umbriel-$WAYLAND_DISPLAY.sock`.

Each request and reply is one JSON object per line:

```sh
printf '{"cmd":"workspaces"}\n' | socat -t 5 STDIO "$UMBRIEL_SOCKET"
```

Replies use `{"ok": ...}` or `{"err": "..."}`. Commands that take arguments send them as an `args` array of strings, one per command-line word.

## Queries

| Request                                                                     | CLI                                                        |
| --------------------------------------------------------------------------- | ---------------------------------------------------------- |
| `{"cmd":"effects"}`                                                         | `umbriel effects --json`                                   |
| `{"cmd":"windows"}`                                                         | `umbriel windows --json`                                   |
| `{"cmd":"focused-window"}`                                                  | `umbriel focused-window --json`                            |
| `{"cmd":"workspaces"}`                                                      | `umbriel workspaces --json`                                |
| `{"cmd":"submap"}`                                                          | `umbriel submap --json`                                    |
| `{"cmd":"layers"}`                                                          | `umbriel layers --json`                                    |
| `{"cmd":"outputs"}`                                                         | `umbriel outputs --json`                                   |
| `{"cmd":"input-capture-permissions"}`                                       | `umbriel input-capture-permissions --json`                 |
| `{"cmd":"input-capture-revoke","args":["<id>"]}`                            | `umbriel input-capture-revoke <id>`                        |
| `{"cmd":"global-shortcuts"}`                                                | `umbriel global-shortcuts --json`                          |
| `{"cmd":"global-shortcuts-configure"}`                                      | `umbriel global-shortcuts-configure`                       |
| `{"cmd":"global-shortcuts-revoke","args":["<application>"]}`                | `umbriel global-shortcuts-revoke <application>`            |
| `{"cmd":"global-shortcuts-edit","args":["<application>","<id>","<chord>"]}` | `umbriel global-shortcuts-edit <application> <id> <chord>` |

## Session lock

Run `umbriel lock --json` or send `{"cmd":"lock"}` to request a lock. Umbriel starts `pollen-greeter` or joins the current lock, including a lock another client has requested. There are no arguments, and there is no unlock command. If the locker cannot be launched, the reply is `{"err":"session lock unavailable"}`.

```json
{ "ok": { "id": 1, "state": "pending", "logind": "umbriel" } }
```

The CLI prints the object inside `ok`. **Only `locked` confirms protection.** Subscribe to `session_lock` before requesting a lock and use a separate connection for the request. If the reply is `pending`, wait for `locked` with the same `id` before proceeding. An `unlocked` event for that ID, another cycle, a lost connection or a timeout is not confirmation.

```json
{ "event": "session_lock", "data": { "id": 1, "state": "locked", "logind": "umbriel" } }
```

- `id` starts at 0 and increases once per lock cycle within this compositor instance. Recovery keeps the same ID. Reconnects receive the current snapshot, not past transitions.
- `state` is `unlocked`, `pending` or `locked`. An attempt that fails before securing the session returns to `unlocked`. A confirmed lock stays `locked` across a locker crash until a client unlocks it.
- `logind` identifies who should set `LockedHint`: `umbriel` when Umbriel reports it, `desktop` when the native desktop should report it instead, or `none` for nested and headless sessions. It does not report whether a write succeeded.

## Actions

Programs run an [action](actions.md) with a typed request instead of the words people type:

```json
{ "cmd": "action", "action": "window-focus", "window": "<window-id>" }
```

`umbriel msg <action> [args...]` parses its words and sends this same request. The reply is `{"ok": null}` or `{"err": "..."}`. A field that the action does not take, a missing required field, a wrong JSON type, or an empty string is rejected with the field named in the error. Optional fields are left out rather than sent empty.

`umbriel msg` prints an `err` reply to stderr and exits with status 1. `window-focus-left`, `window-focus-right`, `window-focus-up`, and `window-focus-down` reply with `{"err": "no focusable window in that direction"}` when there is no window to move to, so a script can stop at the edge of the layout.

| Argument form (see [Actions](actions.md#argument-forms)) | Fields                                                                                                                                                                                                                                                                                    |
| -------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `<cmd...>`                                               | `command`: string, run through the shell                                                                                                                                                                                                                                                  |
| screenshots                                              | optional `pipe` string containing a shell command, and the [options](actions.md#screenshots) with underscores: booleans for switches, an integer `quality`, strings otherwise. `screenshot-output` also accepts an optional `output` string or `pick` boolean                             |
| submap `<name>`                                          | `submap`: string                                                                                                                                                                                                                                                                          |
| `<fraction>`                                             | `fraction`: number                                                                                                                                                                                                                                                                        |
| `<delta>`                                                | `delta`: number                                                                                                                                                                                                                                                                           |
| workspace selector                                       | `workspace`: a position number (1 to 64) or a name string, even an all-digit one; optional `output`: string, with a position only. `workspace-switch` also takes optional `create` and `pull` booleans, and the window and column moves to a workspace take `create`; both require a name |
| `<output>`, `[<output>]`                                 | `output`: string, required or optional as in the argument form                                                                                                                                                                                                                            |
| `<window-id>`, `[<window-id>]`                           | `window`: string, required or optional as in the argument form                                                                                                                                                                                                                            |
| `[<scratchpad>]`                                         | optional `scratchpad`: string                                                                                                                                                                                                                                                             |
| effect `set`                                             | `effect`: string; optional `window` (window, backdrop, and border effects) or `output` (screen effects)                                                                                                                                                                                   |
| effect `cycle`                                           | optional `pool`: string; optional `window` or `output` as for `set`                                                                                                                                                                                                                       |
| `<nits> [--output <output>]`                             | `nits`: number; optional `output`: string                                                                                                                                                                                                                                                 |
| layout mode                                              | `layout`: `"scrolling"`, `"dwindle"`, `"master"`, `"stacking"`, or `"toggle"`; with `"toggle"`, optional `cycle`                                                                                                                                                                          |
| arrangement layout                                       | `layout`: `"scrolling"`, `"dwindle"`, or `"master"` for `workspace-arrange`                                                                                                                                                                                                               |
| `<normal\|tabbed>`                                       | `display`: `"normal"` or `"tabbed"`                                                                                                                                                                                                                                                       |
| `<left\|right\|middle\|double\|drag>`                    | `mode`: `"left"`, `"right"`, `"middle"`, `"double"`, or `"drag"`                                                                                                                                                                                                                          |
| `<index>`                                                | `index`: integer                                                                                                                                                                                                                                                                          |
| `[skip-confirmation]`                                    | optional `skip_confirmation`: boolean                                                                                                                                                                                                                                                     |
| region                                                   | `region`: string                                                                                                                                                                                                                                                                          |
| `<anchor> <x> <y> [--window <window-id>]`                | `anchor`: string; `x`, `y`: integers; optional `window`: string                                                                                                                                                                                                                           |
| `<delta-x> <delta-y> [--window <window-id>]`             | `dx`, `dy`: integers; optional `window`: string                                                                                                                                                                                                                                           |

`umbriel msg screenshot-output DP-1` sends `{"cmd":"action","action":"screenshot-output","output":"DP-1"}`. Adding `--pipe '<command>'` sets the optional `pipe` field. The reply acknowledges the request. Encoding and delivery run asynchronously. For `screenshot-region`, the [selector](actions.md#screenshots) waits for confirmation by default. Enter uses the requested destinations. Space does the same unless it is the region modifier. Without `--pipe`, Ctrl+C copies the region to the clipboard only. Set [`screenshot.confirm_region`](configuration.md#screenshot) to `false` to capture on mouse release. While one image is encoding, Umbriel accepts one more capture. Further requests return an error while a selection is pending or open, or while an image is queued.

`workspace-move-to-output` requires a `destination` string (connector, monitor identity, or `current`). Optional `workspace` and `output` fields select the source as in `workspace-switch`, without `create` or `pull`; `output` requires a position `workspace`.

```json
{"cmd":"action","action":"workspace-move-to-output","destination":"current","workspace":"chat"}
{"cmd":"action","action":"workspace-move-to-output","destination":"current","workspace":2,"output":"DP-1"}
```

`cycle` is an array of two or more distinct layout names. Value ranges match the argument forms. For example:

```json
{"cmd":"action","action":"workspace-switch","workspace":2,"output":"DP-1"}
{"cmd":"action","action":"workspace-switch","workspace":"music","create":true,"pull":true}
{"cmd":"action","action":"window-move-to-workspace","workspace":"3","create":true}
{"cmd":"action","action":"workspace-set-layout","layout":"toggle","cycle":["scrolling","master"]}
{"cmd":"action","action":"workspace-arrange","layout":"master"}
{"cmd":"action","action":"session-quit","skip_confirmation":true}
```

Window entries include IDs, application identity, the `sandbox_engine` of the client's [security context](security.md#sandboxed-wayland-clients) (empty outside one), process ID, geometry, output, workspace, and scratchpad membership. X11 windows report the process ID they publish as `_NET_WM_PID`, or `-1` when they publish none. A member of a [tab group](tab-groups.md) reports `tabbed`, its place among the group's tabs as `tab_index` (from 0, `-1` outside a group), and `tab_hidden` while its group shows another tab; the plain listing marks it `tab` instead of `tile`.

`{"cmd":"focused-window"}` answers with the focused window's listing entry: the window the window actions act on. The seat's focused window wins (for a modal dialog, the dialog itself; for a visible scratchpad window holding the keyboard, that window); while a layer surface or the overview holds the keyboard, the answer falls back to the pointer output's active workspace's remembered focus; and the reply is `{"err": "no focused window"}` while a scratchpad owns the seat with no window focused, or when nothing is focused. The entry is exactly a `windows` entry for that window; its `focused` member stays the workspace-local remembered focus and does not select which window the query answers about.

Window state follows what Umbriel has decided, ahead of the client's redraw, the same way geometry reports layout targets:

| Field                 | Meaning                                                                                                                                                                                                                                                                      |
| --------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `floating`            | Outside the tiled layout                                                                                                                                                                                                                                                     |
| `region`              | Edge placement region (`left`, `right`, `top`, `bottom`, `top_left`, `top_right`, `bottom_left`, `bottom_right`), or `null`; retained under maximize and fullscreen within stacking                                                                                          |
| `title_bar`           | Umbriel's server-side title bar is enabled for this window in its current state                                                                                                                                                                                              |
| `windowed_fullscreen` | Told it is fullscreen by `window-toggle-windowed-fullscreen` while it keeps its size; `fullscreen` stays `false`                                                                                                                                                             |
| `fullscreen`          | Fullscreen                                                                                                                                                                                                                                                                   |
| `maximized`           | Maximized by `window-toggle-maximize` (a full-width column for a tiled window) or by maximize-to-edges                                                                                                                                                                       |
| `maximized_to_edges`  | Maximized without gaps, struts, or borders                                                                                                                                                                                                                                   |
| `pinned`              | Pinned above other windows on every workspace of its output. Its `workspace` is always the output's active workspace                                                                                                                                                         |
| `minimizable`         | Supports minimize in its current placement: a mapped, unattached floating window on a workspace, outside a scratchpad and not pinned. Matches the minimize capability offered to the application; fullscreen or an active move or resize can still reject a minimize request |
| `minimized`           | Hidden by `window-minimize`, the application, or the desktop shell; see [Minimize](window-states.md#minimize)                                                                                                                                                                |
| `visible`             | On its output's active workspace (or pinned), not a hidden tab, not covered by a maximized tile, not minimized, and not in a hidden scratchpad; it may still be scrolled out of view                                                                                         |
| `parent`              | ID of the window the client named as its parent, or `""`                                                                                                                                                                                                                     |
| `column`, `row`       | Place in a scrolling strip, from 0; `-1` for floating windows and other layouts                                                                                                                                                                                              |

Workspace entries include a stable ID, display name, index, output, layout, occupancy, and active and focused states. The `layout` field is `"scrolling"`, `"dwindle"`, `"master"`, or `"stacking"`. Use the `named` boolean instead of guessing from the display name; an explicitly named workspace may still be called `"2"`. `window_count` counts its mapped windows. Pinned windows belong to the output, so neither `occupied` nor `window_count` includes them. `focused_window` is the ID of the window it last focused (`""` when none), `urgent` is set while any of its windows is urgent, and `layout_override` is set while a runtime `workspace-set-layout` replaces the configured layout.

The `previous` boolean marks the previous active workspace on each output, using the same history as `back_and_forth`. It is false for every workspace on an output before its first switch or after its previous workspace is removed. This field is also included in `workspaces` event snapshots.

Use `umbriel workspace-activate ws-7 DP-1` (`{"cmd":"workspace-activate","args":["ws-7","DP-1"]}`) with the `id` and `output` from the same workspace entry. It focuses that output and activates exactly that workspace, even with `back_and_forth` enabled. It never creates or moves a workspace. If the workspace disappeared or moved to another output, the request fails without changing focus.

Layer entries describe layer-shell surfaces such as panels, launchers, and wallpapers: `layer`, `namespace`, `output`, `mapped`, `pid`, `keyboard_interactivity` (`none`, `exclusive`, or `on_demand`), `focused` while the surface holds the keyboard, `exclusive_zone`, `anchor` (the anchored edges), `margin`, and the arranged geometry `x`, `y`, `w`, and `h` in layout coordinates.

Output entries list every connected output, including disabled ones: `name`, `description`, `make`, `model`, `serial`, `config_name` (the [monitor identity](outputs.md), or `null` when the display reports none), `physical_size`, `enabled` (part of the desktop), `powered` (enabled and not switched off by DPMS), `focused`, `active_workspace` (its ID), `position`, `logical_size`, `usable_area` (the part layer-shell exclusive zones leave, in layout coordinates), `transform`, `scale`, `adaptive_sync` (`null` when the output cannot use variable refresh), `hdr_active`, `direct_scanout`, and `modes`, each with `width`, `height`, `refresh_mhz`, `preferred`, and `current`. A disabled output reports a zero `logical_size` and `usable_area`.

`direct_scanout` is `null` while the output is disabled or powered off. Otherwise it holds `active`, `reason` (why the output composites, or `null` while active), and `window` (the scanned-out window's `id`, `app_id`, and `title`, or `null`). Queries report the latest scene buffer accepted by the backend immediately. A successful commit does not guarantee physical presentation. Failed builds, rejected commits, and bufferless cursor or output-property commits do not update this state.

Three diagnostic fields retain successful scene-buffer commit history for each output:

| Field             | Meaning                                                                                                                                             |
| ----------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- |
| `commits`         | Number of accepted scene-buffer commits, composed or scanned out.                                                                                   |
| `scanout_commits` | Number of those commits that used direct scanout, including brief episodes.                                                                         |
| `commit_seq`      | The backend's 32-bit commit sequence for the latest accepted scene buffer. It can wrap and can skip numbers used by commits without a scene buffer. |

The counters survive configuration reloads and power cycles. They reset when Umbriel restarts or the output is destroyed and recreated. Compare snapshots from the same output lifetime to measure activity during a game session. A zero increase in `scanout_commits` means no direct scanout commits occurred during that interval.

Scanout-triggered subscription notifications and routine log messages still wait until a state has held for half a second. Counter increments alone do not trigger subscription events. Other output events can carry a newer snapshot before that interval expires. Poll `outputs` when immediate state or updated counters are needed. See [direct scanout](display-features.md#direct-scanout) for the reasons.

## Effect inspection

`umbriel effects` prints tables; `--json` exposes `presets`, `pools`, `cursor`, and `owners`. Presets and pools keep their configuration declaration order, including includes. Each preset has `name`, `kind`, and current-source `state`: `inert` means missing or empty source, `unreferenced` means no registry entry, `failed` means compilation failed, and `compiled` means a usable program. Border presets also report their configured `overlay`.

Pools have `name`, `kind`, `policy`, and ordered `members`, each with `name` and `held`. Holds count unsuppressed mapped windows, present outputs (including disabled outputs), and the session cursor, independently of visibility or focus. Owners list mapped windows, sorted by stable `id`, followed by present outputs, sorted by `name`. Window owners have `type`, `id`, `app_id`, and `slots` with `border`, `window`, and `backdrop`; output owners have `type`, `name`, and `slots.screen`. The single cursor appears separately in `cursor`.

Each slot reports `name` (the underlying selected preset), `pool` (empty for a plain preset), `source` (`default`, `rule`, or `runtime`), and `suppressed`. Border slots also have `overlay`. An empty pool retains its pool name with an empty selected name. Suppressed and failed selections retain their names. `windows --json` and `subscribe windows` expose these same slot shapes as `border_effect`, `window_effect`, and `backdrop_effect`; the window text table is unchanged.

Inspection never picks, compiles, or binds an effect. Use `effects`, not `outputs`, for screen selections. See [Effects](effects.md) and [Actions](actions.md) for configuration and runtime changes.

## Input capture permissions

`input-capture-permissions` lists remembered grants with `id`, `application`, `capabilities`, and `persist_mode`. Application identifiers can be empty and are not verified display names. The reply never contains restore credentials.

`input-capture-revoke <id>` forgets a grant and stops its live capture sessions. `input-capture-revoke all` forgets every grant. Revoking an already forgotten valid ID succeeds. A state-write error is reported even though matching live capture sessions are stopped. See [Input capture](security.md#input-capture) for approval lifetimes and the state file location.

## Global shortcuts

`global-shortcuts` lists live and remembered shortcuts, grouped by exact `application` ID. Each application has `live` (whether it has an open bridge session) and `shortcuts`. Without `--json`, the command prints a readable listing with quoted requester text. Inspection does not register shortcuts, restore credentials, or change ownership.

`global-shortcuts-configure` opens the application global shortcut editor installed by the portal. It does not modify assignments by itself.

Each shortcut has:

| Field               | Meaning                                                                                                               |
| ------------------- | --------------------------------------------------------------------------------------------------------------------- |
| `id`, `description` | Requester-supplied shortcut ID and description. Application labels are unverified.                                    |
| `session`           | Live bridge session number, or `null` for remembered scope without a current registration.                            |
| `pending`           | The live registration is awaiting physical approval.                                                                  |
| `trigger`           | Assigned chord, or `null`. This describes assignment, including while activation is suppressed by capture or locking. |
| `candidate`         | Resolved chord before conflicts, or `null`. Remembered entries have candidates but no assigned trigger.               |
| `source`            | `config`, `stored`, `preferred`, or `none`.                                                                           |
| `conflict`          | `none`, `unassigned`, `disabled`, `reserved`, or `in_use`.                                                            |

Multiple live sessions or remembered grants can contain the same shortcut ID. Session numbers distinguish live registrations; remembered scope remains visible for IDs not registered in any live session using that grant. Offline candidates do not reserve keys. An unreadable or locked state store returns an error instead of an incomplete listing. Credentials are never included.

`global-shortcuts-revoke <application>` forgets every grant for that exact application ID, deactivates its held shortcuts, and closes its live sessions, including pending review. `global-shortcuts-revoke all` does this for every application. Already forgotten valid application IDs succeed. If durable deletion fails, matching live sessions still close and the command reports an error; credentials may remain usable until deletion succeeds. Successful revocation invalidates stale restore credentials. Configuration overrides remain in the config file, and new sessions need fresh approval.

`global-shortcuts-edit <application> <id> <chord> [<id> <chord> ...]` requests review of changes to one application's previously approved shortcuts. An empty chord clears an assignment. The request only opens a confirmation; it does not change bindings before approval. A stale or cancelled review leaves bindings unchanged. Overrides configured in TOML cannot be edited through this command.

See [Global shortcuts](configuration.md#global-shortcuts) for chord overrides and [Global shortcut approval](security.md#global-shortcut-approval) for permission handling.

## Event stream

Subscribe with:

```json
{ "cmd": "subscribe", "events": ["workspaces", "windows"] }
```

The connection first receives the current state of each family, then a new snapshot whenever that family changes:

```json
{ "event": "workspaces", "data": [] }
```

| Family            | Changes reported                                                                                                                                  |
| ----------------- | ------------------------------------------------------------------------------------------------------------------------------------------------- |
| `theme`           | Colors and corner radius                                                                                                                          |
| `overview`        | Overview opened, or started closing                                                                                                               |
| `keyboard_layout` | Active keyboard layout                                                                                                                            |
| `windows`         | Window identity, geometry, focus, state, visibility, parent, workspace, scratchpad, or effect selection                                           |
| `workspaces`      | Inventory, layout, activity, occupancy, window count, focused window, urgency, output, or focus                                                   |
| `submap`          | Active keybind submap                                                                                                                             |
| `screencast`      | Manual target and focus-following screencast commands                                                                                             |
| `layers`          | Layer-shell surfaces appearing, mapping, closing, moving, resizing, or taking and losing the keyboard                                             |
| `outputs`         | Outputs appearing or leaving, enablement, power, mode, position, scale, transform, variable refresh, HDR, usable area, focus, or active workspace |
| `session_lock`    | [Session lock](#session-lock) requested, confirmed, abandoned or released                                                                         |

Payloads are full snapshots rather than deltas. Replace local state with the newest event instead of trying to merge increments. Identical consecutive payloads are omitted. `windows`, `workspaces`, `layers`, and `outputs` send at most one snapshot every 16 ms, so a burst of changes skips intermediate states and always ends with the newest one. When a change affects both `outputs` and `workspaces`, the `outputs` event comes first.

Floating-window moves and windows carried by `xdg-toplevel-drag-v1` are reported while the drag is still held; `x` and `y` follow the drag position, including when a carried window normally belongs to the tiled layout. Outside a drag, positions report layout targets rather than animation progress. Size updates follow committed client geometry, including mouse and keyboard resizes.

An unknown family returns an error and closes the subscription.

The `overview` payload contains `open` and `mode` (`"workspaces"`, `"spread"` or `"switcher"`). `open` becomes false when closing starts.

The `keyboard_layout` payload contains `names` and the zero-based `current_index`. It is `null` when no physical keyboard has a usable layout, including on subscription and when the last keyboard disconnects.

The `window-switcher-cycle` and `window-switcher-hold` actions accept optional `scope` (`"all"`, `"output"`, `"workspace"` or `"current"`) and `reverse` (boolean, default `false`) fields. For example, `umbriel msg window-switcher-cycle current reverse` steps backward on the current workspace.

### Screencast payload

The `screencast` event carries a monotonically increasing serial and one of six commands:

```json
{"event":"screencast","data":{"serial":12,"kind":"window","identifier":"window-id"}}
{"event":"screencast","data":{"serial":13,"kind":"output","output":"DP-1"}}
{"event":"screencast","data":{"serial":14,"kind":"follow_window"}}
{"event":"screencast","data":{"serial":15,"kind":"follow_output"}}
{"event":"screencast","data":{"serial":16,"kind":"follow_stop"}}
{"event":"screencast","data":{"serial":17,"kind":"clear"}}
```

Every command advances the serial, even when it selects the same source or mode again. Portal backends use that edge so a newly authorized manual stream stays empty until the user performs another target action.

### Theme payload

The `theme` event mirrors `[colors]`, `[colors.border]`, `[colors.overview]`, and `appearance.corner_radius`. `overview.shadow` carries `colors.shadow` when `colors.overview.shadow` is omitted:

```json
{
  "event": "theme",
  "data": {
    "background": "#141419FF",
    "text_primary": "#E8E8EAFF",
    "text_muted": "#8A8A92FF",
    "accent_primary": "#7AA3FFFF",
    "accent_secondary": "#F5C96BFF",
    "warning": "#F5C96BFF",
    "error": "#FF6B6BFF",
    "insert_hint": "#7FC8FF80",
    "backdrop": "#000000FF",
    "shadow": "#0000007F",
    "border": {
      "focused": "#7AA3FFFF",
      "unfocused": "#292933FF",
      "outer": "#1A1A1FFF"
    },
    "overview": {
      "background_tint": "#10101430",
      "workspace_background": "#00000044",
      "badge": "#7AA3FFFF",
      "shadow": "#0000007F"
    },
    "corner_radius": 12
  }
}
```

See [Appearance](appearance.md#colors) for the meaning of each value.

### From the command line

The CLI exposes the same event stream:

```sh
umbriel subscribe workspaces
umbriel subscribe workspaces,windows
umbriel subscribe submap
umbriel subscribe screencast
umbriel subscribe session_lock
```

It writes one JSON line per event until Umbriel exits, the reader closes, or a single line exceeds 1 MiB:

```sh
umbriel subscribe workspaces |
  jq -r '.data[] | select(.focused) | "\(.output) \(.name) \(.layout)"'
```

Because the output is always JSON, `--json` and `-j` are accepted and change nothing. Scripts can pass the flag to every inspection command.

## Audio input

An external analyser, such as Noctalia, can supply a shared 64-band spectrum to [effect shaders](effects.md#audio-input). Keep a dedicated Unix socket connection to `$UMBRIEL_SOCKET` open and send complete newline-delimited JSON snapshots. For example, a silent snapshot is:

```json
{
  "cmd": "effect-audio",
  "version": 2,
  "bands": [
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
  ]
}
```

`version` must be integer `2`; `bands` must contain exactly 64 finite numbers from 0 to 1, ordered low to high. This is a normalized spectrum coordinate, not a promise of exact frequency centers or edges. Noctalia's existing 64-band subscriber output passes through unchanged. Only version 2 is accepted, with exactly the `cmd`, `version`, and `bands` fields.

Each request, including its newline, is limited to 4,096 bytes. The first accepted snapshot claims the feed; another producer receives an error while that connection owns it. Audio connections accept only `effect-audio` requests.

Wait for `{"ok":true}` before sending another snapshot. Send at most 60 per second and replace unsent snapshots with the latest values. An acknowledgment means accepted, not displayed.

Send the analyser's current values on changes and a heartbeat every 100 ms while unchanged. Values should decay or clear to zero when capture stops, and old values must be cleared when switching sources. Zero-valued snapshots keep the feed available, so an idle analyser can keep the connection open.

Availability reports feed freshness. Gain, smoothing, and source selection belong to the analyser. Umbriel does not start or supervise it or capture audio.

Disconnect, malformed or oversized input, or 250 ms without a snapshot closes the feed and clears all bands and availability. Lock and inactive sessions also disconnect the producer and reject audio until active and unlocked. Reconnect with a fresh snapshot to resume. Use a dedicated socket client; `umbriel msg` does not provide this streaming interface.

## Live screen-effect uniforms

External applications can supply numeric uniforms to the selected screen effect on a specific output. Use a dedicated Unix socket connection to `$UMBRIEL_SOCKET` and send complete newline-delimited JSON snapshots:

```json
{
  "cmd": "effect-uniforms",
  "version": 1,
  "kind": "screen",
  "output": "DP-1",
  "uniforms": [
    { "name": "strength", "type": "float", "value": 0.5 },
    { "name": "offset", "type": "vec2", "value": [0.1, 0.2] }
  ]
}
```

Only version 1 is accepted, with exactly the five fields shown. The output must be an enabled connector name, not a monitor identity. Each snapshot contains one to four uniforms with distinct GLSL identifier names of at most 31 characters; the `umbriel_` prefix is reserved. Types are `float`, `vec2`, `vec3`, and `vec4`. Values are finite numbers representable as floats: a scalar for `float`, or an array of the corresponding length for a vector.

Each request, including its newline, is limited to 4,096 bytes. The first accepted snapshot claims exclusive ownership of the output for that connection. Different outputs can have separate producers. Wait for `{"ok":true}` before sending the next snapshot; the reply acknowledges acceptance, not presentation. The latest complete snapshot replaces the previous one and is sampled at effect-frame time, subject to `effects.max_fps`. Unchanged values and values not read by the selected shader do not request extra frames.

Keep sending snapshots while the feed is active, including when values are unchanged. Disconnect or 250 ms without a snapshot clears the feed. Removing the output also clears its feed. Requests are rejected while the session is locked or inactive.

Declare matching uniforms in the screen shader. The compositor supplies only uniforms used by that shader. Missing custom numeric values are zero, including after disconnect and on outputs without a feed. A value with a mismatched GLSL type is ignored. The optional `uniform float umbriel_live_available;` is 1 while a snapshot is available and 0 otherwise; use it to select a fallback when the producer is absent. The feed does not select a screen effect or change input coordinates. Select the effect separately using configuration or an [effect action](effects.md#runtime-selection).

## Inspection commands

`umbriel outputs`, `umbriel color`, `umbriel tearing`, `umbriel layers`, `umbriel keyboard-layouts`, and `umbriel dwell-click-state` print human-readable state. Each accepts `--json`.

`{"cmd":"actions"}` returns every action that keybinds and `umbriel msg` accept, as `{"ok":[{"name": ..., "arguments": ..., "summary": ..., "group": ...}, ...]}`. `arguments` is empty for an action that takes none, and `group` is its [cheatsheet](actions.md) section. The list stays the same while the compositor runs.

## Config commands

`umbriel config validate` checks a configuration and `umbriel config schema` lists the keys it accepts, both without a running compositor.

`umbriel config-replace <path>` loads and watches a different configuration file in the running compositor. The path must be absolute. On success, the new file and its includes replace the previous watch set, and later reloads use the new file. A missing, unreadable, or invalid file returns an error and leaves the active configuration and watch set unchanged. Warnings do not reject a replacement. [Runtime overrides](configuration.md#runtime-overrides) stay applied over the new file.

`umbriel config set`, `config get`, and `config unset` manage [runtime overrides](configuration.md#runtime-overrides). Their requests are `{"cmd":"config-set","args":["<key>","<value>"]}`, `{"cmd":"config-get","args":["<key>"]}`, and `{"cmd":"config-unset","args":["<key>"]}` (or `["--all"]`).

`umbriel config dump` (`{"cmd":"config-dump"}`) returns `{"base": ..., "overrides": ..., "runtime_overrides": ..., "effective": ..., "overrides_path": ...}` so a client can inspect the resolved base configuration separately from persisted and runtime overrides. `base` and `effective` report every key, and each value in one form whatever spelling the file used: `new_exits_fullscreen = "all"` reports `["tiled", "floating", "pinned"]`. `overrides` and `runtime_overrides` hold the values as they were written.

`{"cmd":"config-overrides","set":{...},"unset":[...],"unset_all":false}` applies a batch of dotted-key JSON assignments and removals to the `--overrides` file in one transaction: Umbriel validates the candidate without runtime overrides before atomically writing (or removing when empty) the overrides file, then reloads the live configuration. Setting `include` or aliasing the base config or an include is rejected.

`{"cmd":"config-schema"}` returns the `options` list of `umbriel config schema --json` for the running compositor, which can differ from the installed one after an update. A key without a `default` stays unset until you configure it. The list stays the same while the compositor runs.

### Output previews

With `--overrides <file>`, a client can try a [display configuration](outputs.md#preview-display-changes) before saving. Send one request per line on the control socket. Use the ID from the preview reply in either follow-up request.

```json
{"cmd":"output-preview","set":{"output.DP-1.scale":1.25,"output.DP-2.position":[2048,0]},"unset":["output.DP-1.mode"]}
```

Umbriel replies with `{"ok":{"id":1,"timeout_ms":15000}}` after applying the layout. Inspect the live geometry with `outputs`. The saved file and runtime overrides stay unchanged.

- `{"cmd":"output-confirm","id":1}` saves the previewed changes and ends the countdown.
- `{"cmd":"output-revert","id":1}` restores the previous layout immediately.

Both return `{"ok":null}` on success. A stale ID returns an error. If Umbriel cannot send the preview ID, it restores the previous layout immediately. Once the reply is sent, each request can use a fresh connection. Umbriel reverts after 15 seconds without confirmation. If the restore fails, a follow-up request for that ID reports the failure. A failed save, a successful configuration reload or a change to the set of connected displays also cancels the preview.

Use the same dotted `set` and `unset` keys as `config-overrides`. An unset previews the underlying value, including automatic placement. Only display settings on connected outputs are accepted. Screen effect selections take effect on confirmation and startup focus applies at the next login. Workspace and layout rules, whole tables and `unset_all` are excluded. At least one display must stay on. Only one preview can run at a time. Clear any temporary `output` overrides first. Output management changes are refused while the preview is active.

## Shell completions

`umbriel completions <bash|zsh|fish>` prints a completion script. Packages install it for bash, zsh, and fish under `share/bash-completion/completions`, `share/zsh/site-functions`, and `share/fish/vendor_completions.d` with no further setup; an uninstalled build can eval it instead:

```sh
eval "$(umbriel completions bash)"       # bash
eval "$(umbriel completions zsh)"        # zsh
umbriel completions fish | source        # fish
```

Completion covers every action and its arguments, every IPC subcommand and its flags, the `config` subcommands (`validate`, `schema`, `set`, `get`, `unset`, `dump`), `subscribe` event names, and `completions` shells. Action arguments complete the vocabulary their parser accepts: layout modes and `toggle` sequences, window regions, stacking anchors, `normal`/`tabbed`, scratchpad and submap names, effect preset and pool names, and `--output`/`--window`/`--index`/`--create`/`--pull`/`--all` flags that the action takes.

Configured names (outputs, workspaces, scratchpads, submaps, effect presets and pools) come from the configuration file and need no session. Output names, window ids, workspace names, and effect pool names also come from the running compositor when it answers within a 120 ms budget that covers the whole request (connect, send, and reply); a stopped or absent compositor simply leaves those arguments out. Set `UMBRIEL_COMPLETE_LIVE=0` to skip that query entirely. `umbriel complete -- <word>...` is the callback the scripts use: it prints `candidate<TAB>description` lines, or exits 2 for a path (`-c`) and 3 for a command line (`spawn`, the startup `-s` flag), which the shell completes itself.

## Xwayland settings

Use `umbriel xwayland-settings "Example Sans 11.25" "Example"` (`{"cmd":"xwayland-settings","args":["Example Sans 11.25","Example"]}`) to publish an interface font and icon theme to X11 applications through XSETTINGS. This requires [Xwayland and its XSETTINGS manager](configuration.md#general).

Each call replaces both names for the current compositor session. Use an empty string to remove either setting. The font is a Pango description with a size in points. Umbriel already accounts for output scale in the announced DPI. You can set these names before the first X11 application starts.

## Virtual outputs

| Request                                                                                             | CLI                                   |
| --------------------------------------------------------------------------------------------------- | ------------------------------------- |
| `{"cmd":"output-create","args":["<name>"]}` or `{"cmd":"output-create","args":["<name>","<mode>"]}` | `umbriel output-create <name> [mode]` |
| `{"cmd":"output-destroy","args":["<name>"]}`                                                        | `umbriel output-destroy <name>`       |

`output-create` replies with the new output's name. Its optional mode is in the `WIDTHxHEIGHT[@HZ]` form. Both commands reply with an error for a name that is invalid, already taken, or unknown, and `output-destroy` refuses outputs backed by a real display. See [Virtual outputs](outputs.md#virtual-outputs).
