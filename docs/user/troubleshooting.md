# Troubleshooting

## Configuration errors

Configuration warnings and errors appear in a panel on the primary output, and `umbriel config validate` checks a file without a running session. See [Diagnostics](configuration.md#diagnostics).

## Screen sharing picker missing after login

Start the session through `start-umbriel` and install the matching `umbriel.service` alongside the compositor binary. The packaged service uses `Type=notify` to hold the graphical session targets until Umbriel is ready; portal services with `After=graphical-session.target` then inherit the published session environment. No portal service override is required for this startup ordering.

If the picker is still missing, inspect the service and portal logs:

```sh
systemctl --user cat umbriel.service
journalctl --user -b \
  -u xdg-desktop-portal.service \
  -u xdg-desktop-portal-umbriel.service \
  -u xdg-desktop-portal-gtk.service \
  --no-pager
```

A portal that was already running before the session startup transaction can retain an earlier environment. Umbriel does not automatically restart portal services. Nested and unmanaged launches do not provide the packaged service's readiness ordering.

## Cursor stutters under heavy CPU load

Umbriel requests `SCHED_RR` real-time scheduling at priority 1 when it starts, so it does not wait behind CPU-heavy work such as a large build. Programs it launches keep normal scheduling. The request needs `CAP_SYS_NICE` or an `RLIMIT_RTPRIO` of at least 1; without either, Umbriel runs with normal scheduling.

Check the policy of the running compositor with `chrt -p "$(pidof -s umbriel)"`.

With systemd, the compositor service inherits its limits from the user manager, so set the limit there. This also allows every other process of your user to request real-time priority 1:

```ini
# /etc/systemd/system/user@.service.d/rtprio.conf
[Service]
LimitRTPRIO=1
```

Run `sudo systemctl daemon-reload`, then reboot.

Without the systemd user service (dinit or a direct launch), the compositor inherits the limits of the login session, which `pam_limits` sets. Replace `youruser` with your user name, then log in again:

```text
# /etc/security/limits.d/rtprio.conf
youruser - rtprio 1
```

## Logs

Umbriel writes its main log to `$XDG_CACHE_HOME/umbriel/umbriel.log`. If `XDG_CACHE_HOME` is unset, the fallback path is `~/.cache/umbriel/umbriel.log`. The previous file is retained as `umbriel.log.1` when the current log reaches 1 MiB.

Messages from wlroots appear with the `[wlr]` tag at info level and above. To include wlroots debug output when reporting a rendering or display problem, start Umbriel with `UMBRIEL_WLR_DEBUG=1` set in its environment.

When standard output or standard error is connected to a TTY, raw writes from Umbriel and its child processes are redirected to `$XDG_CACHE_HOME/umbriel/umbriel-stderr.log`, or `~/.cache/umbriel/umbriel-stderr.log` when `XDG_CACHE_HOME` is unset.

## A launched program does not appear

A `spawn` action, an autostart entry, and the `-s` startup command hand their command to `/bin/sh`, so what they report is the handoff and nothing about the program. Each launch is recorded in Umbriel's own log, naming the command and the process it forked, and the scope unit that owns that process when the session runs applications in their own scopes:

```text
launch requested for 'kitty' (pid 4210, unit app-umbriel-1180-3.scope) on WAYLAND_DISPLAY=wayland-0
launch requested for 'events.lid_close' (pid 4211, unit app-umbriel-1180-4.scope, command 'umbriel msg output-disable eDP-1') on WAYLAND_DISPLAY=wayland-0
```

The command appears in the record when Umbriel launched it on behalf of something else with a name of its own, such as a lid-close event or a scratchpad's `spawn_when_empty`. A session that does not run applications in their own scopes has no unit.

`journalctl --user -u umbriel.service | grep 'launch requested'` lists every launch the compositor performed in a session started through `start-umbriel`: it writes that record from its own process, so it appears whether or not the program does anything. A session started any other way has no journal entry, and its record is in `umbriel.log`.

What the program itself wrote is reachable with the identifier query, including a shell diagnostic for a name that resolves to nothing:

```text
journalctl --user -t umbriel
```

journald resolves the unit from the process that writes, so a program that is still running when it writes is attributed to the scope unit the launch record named: `journalctl --user -u app-umbriel-1180-3.scope`. A program that writes and exits at once, which is what a missing command does, may be recorded with the `umbriel` identifier and no unit, because there is no process left to look up. Such a record is missed by a unit query and still found by `-t umbriel`. A program that writes nothing, or redirects its own diagnostics away, leaves only the launch record. Under a TTY the child's own output also reaches `umbriel-stderr.log`.

## Game menus open as separate windows

Some Wine and Proton builds that run natively on Wayland open context menus as untitled, unparented windows. Window rules apply to them, but they carry no position, so they can open centered or maximized, and hovering on the way to the menu can refocus the game. Run the game through Xwayland instead. For Proton, set this Steam launch option:

```sh
PROTON_ENABLE_WAYLAND=0 PROTON_USE_WAYLAND=0 %command%
```

Restart the game afterward. Its window should then report `xwayland: true` in `umbriel windows --json`.

## Mouse look jitters or snaps back in SDL games

An [SDL X11 input bug](https://github.com/libsdl-org/SDL/issues/16163) can make captured mouse movement jitter or snap back while menus still work normally. Fullscreen, workspace, or focus changes can expose the problem. The SDL3 fix is included in 3.4.18; a game may bundle an older SDL even when the system package is current.

If the game's SDL build supports Wayland, select its native Wayland backend with `SDL_VIDEODRIVER=wayland` on the game process. This variable works with SDL2 and is [also supported by SDL3](https://wiki.libsdl.org/SDL3/README-migration). SDL3 gives `SDL_VIDEO_DRIVER` precedence if both names are set, so remove any conflicting `SDL_VIDEO_DRIVER` setting.

- **Native Steam games:** set **Launch Options** to `SDL_VIDEODRIVER=wayland %command%`.
- **Prism Launcher, for SDL-based Minecraft versions and modpacks:** open the instance's **Edit → Settings → Custom Commands**, enable the instance's custom command settings, and set **Wrapper command** to `env SDL_VIDEODRIVER=wayland`. The wrapper applies the variable even when Prism Launcher is already running.

Restart the game, test mouse look, and check that its window reports `xwayland: false` in `umbriel windows --json`. Remove the launch option or wrapper command to undo the override.

If the bundled SDL3 lacks a Wayland backend, update the game's bundled SDL3 runtime to 3.4.18 or newer to get the X11 input fix. Keep the override specific to the affected game; the session-wide [environment settings](configuration.md#environment) affect all applications started in the session.

## Reporting a problem

Report problems on the [issue tracker](https://github.com/noctalia-dev/umbriel/issues) or ask on [Discord](https://discord.noctalia.dev). Include the Umbriel version (`umbriel --version`), your distribution and GPU, the relevant part of `umbriel.log`, and a small reproduction.
