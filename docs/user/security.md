# Security

## Session locking

Install a matching `pollen-greeter` and its PAM helper, then press Mod+Ctrl+L or run `umbriel lock`. The `session-lock` action uses the same locker. Umbriel looks for `pollen-greeter` on its own `PATH` and requires an absolute executable path. Use trusted, absolute directories on that path. To wait for protection before suspending, use the [lock reply and event](ipc.md#session-lock).

Umbriel keeps the current desktop visible while an `ext-session-lock-v1` client prepares a mapped lock surface for every active output. The client has up to three seconds to provide those surfaces. Umbriel then switches every output to the lock scene and reports the session as locked only after each active output has presented a secure frame.

If a client stalls or omits an output, the handoff continues after the deadline with an opaque compositor-owned blank. Its RGB color comes from `[colors].backdrop`; its alpha is always fully opaque. A client that exits after the secure handoff leaves this blank in place, so the desktop cannot be exposed by a crashed locker.

Umbriel reserves a private connection for the managed locker. If the process exits before the handoff or fails to request a lock within one second, Umbriel retries once. If both attempts fail, the session remains unlocked. Once the handoff begins, Umbriel keeps input blocked and restarts the locker with increasing delays, up to four seconds between attempts. Another client cannot take its place. If the executable was removed, restore it at the same path.

You can still run an independent `ext-session-lock-v1` locker when there is no managed request. Umbriel does not restart it. If it crashes after the handoff, another independent locker can take over and unlock the session.

## Login with Pollen

[`pollen-login`](getting-started.md#login-with-pollen) starts `umbriel --greeter /absolute/path/to/pollen-greeter` with the absolute path to its private socket in `POLLEN_LOGIN_SOCKET`. Umbriel passes this path to the login prompt. The prompt talks directly to the manager, which authenticates the user and starts the chosen session.

The login compositor reads no desktop configuration and accepts no startup commands or overrides. It exposes no public Wayland or Umbriel socket and starts no desktop services, Xwayland or global shortcuts. If the prompt crashes, Umbriel keeps the public background visible and starts a fresh prompt. The greeter explicitly ends the private lock after a successful sign-in.

The login compositor keeps an active display mode when the monitor still advertises it, with the preferred mode as a fallback. It keeps diagnostics off the login terminal. Redirect standard error to a log or the journal to inspect startup. On a normal shutdown, Umbriel presents a black frame on each active display before handing it back. The login manager or session controller can still bring up the text console between sessions.

`pollen-login` sets `UMBRIEL_HANDOFF_SOCKET` for each native compositor it starts. Umbriel accepts a public background over a local connection to the root manager. It keeps the sealed image (up to 128 MiB) for displays that connect or return after a VT switch.

On the desktop, Umbriel removes the startup image as soon as an opaque background layer covers the display and finishes fading in. After five seconds it removes the image even if no wallpaper client starts, revealing `[colors].backdrop` wherever the desktop is transparent. The timeout applies separately to each display.

On logout Umbriel requests a fresh background, renders it with the display's color transform and continues handling seat changes until the manager releases it or disconnects. If the manager stops responding, Umbriel exits after 40 seconds. No client surfaces pass to the next session. A missing image falls back to a solid color. A crash or a failed switch can still expose the console.

For a saved display layout, the login manager can set `UMBRIEL_GREETER_OUTPUTS` to an absolute path to a root-owned TOML snapshot before starting the login compositor. The file must be a regular file, at most 64 KiB, with no group or other write access. Use one `[[display]]` table per connected monitor. Each table contains the connector `name`, `monitor` (the `config_name` from `umbriel outputs --json`, or an empty string), `enabled`, pixel `width` and `height`, `refresh_mhz`, logical `x` and `y`, `scale` and the Wayland `transform` number (0 to 7). The login compositor ignores the snapshot if monitors or advertised timings no longer match, the data is invalid or all displays would be disabled. It reads the layout once before starting the private client and checks the connected displays again when they return.

## X11 desktop input

X11 applications can request control of the pointer and keyboard through XTest. Steam uses this for its desktop controller mappings. Umbriel receives these requests through its native EIS backend and asks for permission before allowing desktop input.

Press Enter to allow the requesting application for the current Umbriel session, or Escape to deny it. Other keys and pointer clicks leave the prompt open, so a stray press does not deny it by accident. Allow and deny decisions last until Umbriel restarts. Input received through this XTest emulation path cannot approve another permission prompt.

To skip the prompt, set:

```toml
[input]
x11_input_allow = true
```

This lets **any** X11 application running as your user control your pointer and keyboard without asking. X11 applications report their own name, so Umbriel cannot limit this to Steam or another trusted application. It is off by default.

While the session is locked, Umbriel releases held emulated keys and buttons and discards further emulated input. That input is not replayed after unlock. Physical input devices continue to work on the lock screen.

This requires Xwayland built with libei support. No Steam preload library, device permission change, or RemoteDesktop portal implementation is required for this XTest input path.

## Input capture

Umbriel and a matching `xdg-desktop-portal-umbriel` support version 2 of `org.freedesktop.portal.InputCapture`. Applications can request capture for keyboard and pointer sharing, then activate it by crossing an approved screen-edge barrier. Actual input events use the standard EI transport.

| Feature                                                 | Support                                                                   |
| ------------------------------------------------------- | ------------------------------------------------------------------------- |
| Keyboard events and modifiers                           | Supported                                                                 |
| Pointer motion, buttons, and scrolling                  | Supported                                                                 |
| Keyboard-only or pointer-only sessions                  | Supported; capability masks `1`, `2`, or `3`                              |
| Logical screen zones and exterior edge barriers         | Supported, including negative output positions and scaled outputs         |
| `CreateSession2`, `Start`, enable, disable, and release | Supported                                                                 |
| Permission persistence and restore tokens               | Optional explicit approval, for the application lifetime or until revoked |
| Clipboard sharing through the capture session           | Not supported                                                             |
| Touchscreen, tablet, and touchpad gesture capture       | Not supported                                                             |
| RemoteDesktop portal input injection                    | Not provided by InputCapture                                              |

When an application starts a new capture session, Umbriel displays its own permission prompt. Press Enter on a backend keyboard to allow that session once. If the application requests permission persistence, press **R** to remember approval for the lifetime shown in the prompt: while the application runs, or until revoked. Any other non-modifier key or pointer click denies it. Wayland virtual keyboards and emulated EI input cannot approve or remember capture. The application label is supplied by the requester; its name alone never restores permission.

Remembered approval is available to any application using the standard restore-token flow, including applications with an unidentified label. Applications must save and supply the token returned by the portal. Invalid, expired, or revoked tokens and requests for additional capabilities require fresh approval. Applications that do not request persistence continue to ask for each new session. Remembering input permission does not grant clipboard access.

Inspect and revoke grants with:

```sh
umbriel input-capture-permissions
umbriel input-capture-revoke <id>
umbriel input-capture-revoke all
```

Revocation stops sessions using the grant. Application-lifetime grants expire when the application's D-Bus connection disappears. Durable grants survive restarts and are stored privately in `$XDG_STATE_HOME/umbriel/input-capture-permissions.json`, defaulting to `~/.local/state/umbriel/input-capture-permissions.json`. Treat restore tokens as private credentials; the permission listing never exposes them.

Enabling a session arms its barriers. Capture begins only when Umbriel detects a permitted crossing. While a capability is captured, its events go to the approved EI receiver instead of local clients. Press **Ctrl+Alt+Escape** on a backend keyboard to stop capture and restore local control. The application must enable the session again before another crossing can activate capture.

Locking, VT/session deactivation, transport failure, and session closure stop capture. Output geometry changes disable capture and invalidate its barriers. Touchscreen and tablet input also restore local control. Pointer constraints, held pointer buttons, and compositor grabs prevent a barrier from taking over an existing interaction. Held input is released during handoff so it cannot remain pressed after capture ends. Lock-screen input is never exported.

Install matching versions of Umbriel and the portal backend. The portal frontend must support InputCapture; version 2 calls require a frontend exposing version 2. The integration checks exercise the real `xdg-desktop-portal` 1.22.1 frontend. No configuration option or additional libei package is needed in Umbriel.

For Deskflow with multiple monitors, use version 1.27 or newer. Deskflow 1.26 can submit duplicate barrier IDs and fail to arm capture.

## Global shortcut approval

Umbriel's private global-shortcut bridge asks for approval before registering new shortcut IDs. The requesting application's label is unverified. Review the displayed shortcut IDs, descriptions, candidate chords, and any conflicts. Long requests span multiple pages within the current output's usable area.

Press Enter on a physical keyboard to review the next page. On the final page, a fresh Enter approves the complete request and remembers its shortcut scope. Holding Enter, Wayland virtual keyboards, and emulated input cannot advance or approve. Any other non-modifier physical key or a pointer click cancels. Output changes restart page review. Changes to global shortcuts, keybinds, general settings, input settings, security-context rules, or the system keymap cancel the pending request. Cosmetic reloads leave it open. Approval fails when no panel can be shown or another confirmation, input capture, or session lock prevents review.

Remembered approval is restored only with a private, compositor-issued credential for the same application and shortcut IDs. Application labels alone do not restore it. The store is `$XDG_STATE_HOME/umbriel/global-shortcuts.json`, defaulting to `~/.local/state/umbriel/global-shortcuts.json`. Ordinary configured keybinds and compositor escape chords take priority. Shortcuts do not activate during capture, locking, a confirmation, shortcut inhibition, an active submap, or session inactivity.

Changes submitted by the graphical shortcut editor use the same physical review panel. The editor can propose changes only to already approved IDs. A cancelled or stale review leaves stored assignments unchanged; configured overrides remain authoritative.

Inspect and revoke shortcut approval with:

```sh
umbriel global-shortcuts
umbriel global-shortcuts --json
umbriel global-shortcuts-revoke org.example.App
umbriel global-shortcuts-revoke all
```

Inspection includes unassigned candidates and conflict reasons, without exposing restore credentials. Revocation closes matching live sessions and cancels pending review. A durable deletion failure is reported even though live sessions stop; retry revocation before relying on a credential being permanently invalid. See [Global shortcuts IPC](ipc.md#global-shortcuts) for the reply fields and failure behavior.

## Sandboxed Wayland clients

Umbriel supports version 1 of the [Wayland security-context protocol](https://wayland.app/protocols/security-context-v1). It is always enabled.

A sandbox engine can create a restricted Wayland connection and label it with the sandbox engine, application, and instance. Umbriel then limits the protocols available through that connection. This does not create the sandbox or display permission prompts.

### Restricted capabilities

Restricted clients retain the protocols needed for ordinary windows, rendering, focused input, clipboard use, output discovery, idle inhibition, and activation. Umbriel withholds compositor-wide authority, including:

- Screen and window capture
- Direct access to the input-capture and global-shortcut bridges
- Virtual input and input-method ownership
- Clipboard-manager access
- Layer shell and session locking
- Gamma and output configuration
- DRM leasing of non-desktop displays
- Global workspace and window control
- Creation of nested security contexts

Trusted host services such as xdg-desktop-portal can mediate privileged operations for a sandboxed application.

Any application running as your user on the ordinary Wayland socket can request screenshots through `umbriel_screen_capture_manager_v1` without a prompt. Umbriel sends the result only to the client that requested it. Once the session is fully locked, these clients can still request [output screenshots](actions.md#screenshots). The image contains only the lock screen, including any information the locker displays. Window capture and interactive selection remain blocked.

One application at a time can also receive the captures started by your own screenshot shortcuts, through `umbriel_screenshot_handler_v1`. The first to ask keeps the role until it disconnects, and Umbriel logs the process ID of each accepted or refused application. The role is exclusive but does not verify which application holds it. Sandboxed applications can never use it, even with a rule below.

New protocols remain hidden from restricted clients until they receive a security review.

### Per-application grants

Use `[[security_context_rule]]` when a sandboxed application needs a protocol without a portal equivalent:

```toml
[[security_context_rule]]
match.sandbox_engine = 'org\.flatpak'
match.app_id = 'org\.example\.ClipboardManager'
allow_globals = [
  "ext_data_control_manager_v1",
  "zwlr_data_control_manager_v1",
]
```

Umbriel supports both data-control variants. Existing clipboard managers often use the `zwlr_` variant, so grant both unless the application is known to use only `ext_`.

| Selector               | Description                                                |
| ---------------------- | ---------------------------------------------------------- |
| `match.sandbox_engine` | Exact regular-expression match against the sandbox engine. |
| `match.app_id`         | Exact regular-expression match against the application ID. |

`allow_globals` lists additional Wayland globals to expose. Every matching rule contributes its values.

Selectors are optional. A rule without selectors applies to every restricted client, so avoid broad grants. Patterns match the complete value rather than a substring. Either selector takes one pattern or an array of them, and any one of them matching is enough.

Rules are additive and cannot remove the base protocol set. Restricted connections cannot access `wp_security_context_manager_v1` or `umbriel_screen_capture_manager_v1` even if listed. Changes apply only to new connections, so restart an application after changing its grants.

Invalid entries are ignored with a configuration warning.

### Rules for sandboxed windows

`[[window_rule]]` can select windows by the sandbox engine of their connection with `match.sandbox_engine`. Unlike the selectors of `[[security_context_rule]]`, it follows the other window-rule patterns: it matches any part of the value, so anchor it with `^` and `$`. A window whose application did not connect through a security context never matches.

```toml
# Keep sandboxed windows out of screenshots and screen sharing
[[window_rule]]
match.sandbox_engine = '^org\.flatpak$'
block_capture = true
```

`umbriel windows --json` reports each window's `sandbox_engine`, empty outside a security context.

### Security boundary

The protocol restricts one Wayland connection. It does not restrict files, processes, devices, networking, D-Bus, X11, or other host interfaces.

For the restriction to matter, the sandbox must expose only its restricted Wayland socket. It must also control access to:

- Umbriel IPC through `$UMBRIEL_SOCKET`
- Host D-Bus services
- X11 through `$DISPLAY`
- Devices and other host resources

The sandbox engine supplies the application metadata, so a grant is only as trustworthy as that engine. Clients connected through the ordinary Wayland socket remain unrestricted.

Treat security contexts as one part of a sandbox boundary, not as complete application isolation.
