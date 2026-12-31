# Packaging Umbriel

Notes for distribution packagers. End-user installation documentation lives in the [README](README.md) and at [docs.noctalia.dev](https://docs.noctalia.dev/umbriel/).

## Package description

Use this short description for package metadata:

> A Wayland compositor built on wlroots.

## Identity

|                  |                                                                   |
| ---------------- | ----------------------------------------------------------------- |
| Name             | `umbriel`                                                         |
| Homepage         | <https://github.com/noctalia-dev/umbriel>                         |
| Documentation    | <https://docs.noctalia.dev/umbriel/>                              |
| License          | MIT ([LICENSE](LICENSE))                                          |
| Version          | Meson `project(... version: ...)` in [`meson.build`](meson.build) |
| Binary           | `umbriel`                                                         |
| Session launcher | `start-umbriel`                                                   |
| Wayland session  | `umbriel.desktop`                                                 |

Umbriel is Linux-only. The project flake builds `x86_64-linux` and `aarch64-linux` packages.

## Build

Umbriel requires a C++23 compiler and standard library. It uses Meson and Ninja, with `pkg-config` and `wayland-scanner` needed during configuration.

A source tarball or `git archive` of a tag is complete.

Configure, build, and install with the intended final prefix:

```sh
meson setup build --buildtype=release --prefix=/usr
meson compile -C build
meson install -C build
```

The configured data directory is compiled into Umbriel so it can locate the packaged default configuration. Do not configure with one prefix and relocate the installed files to another prefix.

The `tests` feature option defaults to `auto`, which defines unit tests, harness clients, and umbrielfx checks only for unsanitized debug builds, so the release build above compiles nothing but the compositor and its installed data. Pass `-Dtests=disabled` to state that intent explicitly, or `-Dtests=enabled` to get the suite in a release build:

```sh
meson setup build --buildtype=release --prefix=/usr -Dtests=enabled
meson compile -C build
meson test -C build
```

`jemalloc` is optional and recommended on glibc. The `jemalloc` Meson feature defaults to `auto`. It is skipped on non-glibc systems.

## umbrielfx

Umbriel's scene graph and GLES2 renderer live in `umbrielfx/`, a hard fork of [SceneFX](https://github.com/wlrfx/scenefx). It builds in-tree as a static archive and is not installed, so there is no `scenefx` package to satisfy.

An installed SceneFX package is not a substitute and is never consulted. If a distribution already ships SceneFX, the two are unrelated and can coexist.

The archive is linked as a whole so its internal utility symbols survive distribution-provided LTO and archive member pruning.

## Dependencies

### Build and link dependencies

- wlroots 0.20.1 or newer, and strictly below 0.21, built with session and libinput support, plus Xwayland support unless `-Dxwayland=disabled` is set: `umbrielfx` compiles against wlroots' private struct layouts
- wayland-server 1.24 or newer, plus the Wayland client library
- wayland-protocols 1.47 or newer
- libxkbcommon 1.10.0 or newer (pkg-config: `xkbcommon`), required for server-side keyboard lock and latch updates
- libinput 1.29 or newer
- libeis 1.3 or newer (provided by libei)
- libudev, required for native `[drm]` GPU exclusion support
- pixman 0.43 or newer
- libdrm 2.4.129 or newer
- libdisplay-info 0.3 or newer
- Cairo, PangoCairo and libpng
- tomlplusplus
- nlohmann-json
- xcb, xcb-icccm, xcb-ewmh, xcb-shape, and xcb-randr, unless `-Dxwayland=disabled` is set
- libei 1.3 or newer when the `tests` feature is enabled, plus xcb-present, xcb-render, xcb-xfixes, xcb-xinput, and xcb-xtest when Xwayland support is built
- EGL, GLES2, and GBM
- lcms2, optional (the single `lcms2` meson feature option gates both ICC paths); without it `umbrielfx` rejects client ICC profiles and keeps only its parametric color transforms, the compositor's ICC characterization for `color_profile` falls back to a warning plus the EDID chain, and `icc_v2_v4` is not advertised
- jemalloc on glibc, optional

The canonical dependency declarations are in [`meson.build`](meson.build). Distribution package names vary.

`xcb-shape` comes from libxcb and has no additional minimum-version requirement. Debian and Ubuntu split its build files into `libxcb-shape0-dev` and its runtime library into `libxcb-shape0`. On openSUSE, the existing `libxcb-devel` build package provides `xcb-shape.pc` and the headers; the runtime library is `libxcb-shape0`. Arch, Fedora, Alpine, Nix, Guix, and Void include the shape library in their existing libxcb package.

### Runtime dependencies

| Dependency                                 | Role                                                                                  |
| ------------------------------------------ | ------------------------------------------------------------------------------------- |
| `Xwayland`                                 | X11 application support when `general.xwayland` is enabled                            |
| `xdg-desktop-portal-umbriel`               | ScreenCast, Screenshot, and InputCapture portal backend                               |
| A usable font stack                        | Internal overlays and configuration diagnostics                                       |
| A Wayland-capable graphics and input stack | DRM or nested compositor operation through wlroots                                    |
| `libsystemd`/`libelogind` 243+, optional   | Loaded at runtime for the systemd-localed keymap and the logind `LockedHint` property |

`Xwayland` must be discoverable on `PATH`. It may be omitted when a package or installation deliberately disables Xwayland in the configuration, or when Umbriel is built with `-Dxwayland=disabled`. Such a build accepts the `general.xwayland*` and `input.x11_input_allow` keys, so configurations stay portable, but they have no effect.

For a native launch with a working systemd user manager, `start-umbriel` runs the compositor as `umbriel.service`. Umbriel uses `systemd-run` from that existing systemd installation to place application commands in transient scopes under `app.slice`. Systemd-managed sessions require systemd 254 or newer so command arguments can be passed without systemd-side environment expansion. A running dinit user manager can supervise session services instead, while the compositor stays in the login session. dinit is an optional runtime integration; direct and nested launches need neither manager.

Meson's `-Dinit=all` default installs both sets of session services. Use `-Dinit=systemd` or `-Dinit=dinit` to install only the selected manager's files, or `-Dinit=none` to omit both. The launcher only selects a manager enabled at build time, falling back to direct execution if none is available. With `none`, it always launches directly without starting packaged session services.

The packaged config contains a `spawn kitty` keybind as an editable example. Kitty is not an Umbriel runtime dependency and does not need to be forced into the compositor package.

## Installed layout

```text
<prefix>/bin/umbriel
<prefix>/bin/start-umbriel
<prefix>/bin/start-umbriel-desktop
<prefix>/share/umbriel/config.toml
<prefix>/share/wayland-sessions/umbriel.desktop
<prefix>/lib/systemd/user/umbriel.service
<prefix>/lib/systemd/user/umbriel-session.target
<prefix>/lib/systemd/user/umbriel-shutdown.target
<prefix>/lib/dinit.d/user/umbriel
<prefix>/lib/dinit.d/user/umbriel-session
<prefix>/share/umbriel/effects/<kind>/<name>/{shader.glsl,effect.toml}
```

`lib/systemd/user/` and `lib/dinit.d/user/` service files are installed according to the `init` build option.

`share/umbriel/config.toml` is required. It is installed directly from [`examples/config.toml`](examples/config.toml) and serves as the default when no user or system configuration exists.

Bundled effect presets install under `share/umbriel/effects/`; users include an `effect.toml` and select its name, and nothing is active until selected.

The desktop entry must launch `start-umbriel`. The generated launcher and compositor service definitions contain the configured absolute path to the `umbriel` binary. Packages using nonstandard paths must preserve these configured references.

### Shell completions

Meson does not install completion files. Generate them from the built binary and install them in the distribution's completion directories:

```text
umbriel completions bash  → share/bash-completion/completions/umbriel
umbriel completions zsh   → share/zsh/site-functions/_umbriel
umbriel completions fish  → share/fish/vendor_completions.d/umbriel.fish
```

This is a packaging step rather than a Meson install rule because running the target binary during installation breaks cross-compilation.

## Configuration lookup

Without `-c`, Umbriel selects the first existing configuration in this order:

1. `$XDG_CONFIG_HOME/umbriel/config.toml`, normally `~/.config/umbriel/config.toml`
2. `umbriel/config.toml` under each directory in `$XDG_CONFIG_DIRS`, normally `/etc/xdg/umbriel/config.toml`
3. The optional configuration supplied by a named desktop session
4. `<datadir>/umbriel/config.toml`, compiled from the Meson installation paths
5. Internal defaults when none of those files exist

Umbriel captures these candidate paths at startup and watches them for the session. Creating a higher-priority file or removing the current file re-evaluates the lookup without a restart. A selected file with syntax or validation errors does not fall through to the next candidate; the last valid configuration remains active until the file is corrected or removed.

Umbriel never writes a user configuration automatically. An explicit `-c` path stays fixed and never uses the fallback chain.

Users can copy the packaged starting point with:

```sh
mkdir -p ~/.config/umbriel
cp /usr/share/umbriel/config.toml ~/.config/umbriel/config.toml
```

Adjust `/usr/share` when using a different installation prefix.

## Nix integration

The Nix package installs the default configuration into its own store output:

```text
/nix/store/<hash>-umbriel/share/umbriel/config.toml
```

That exact data directory is compiled into the corresponding binary. The NixOS module installs the package and therefore needs no global config file.

Home Manager and hjem leave the user config absent when `programs.umbriel.settings` is `null`. Providing settings generates `$XDG_CONFIG_HOME/umbriel/config.toml`, which takes priority over the packaged file.

## Session integration

Install `umbriel.desktop` under `share/wayland-sessions` so display managers can discover the session. It invokes `start-umbriel`. Among enabled integrations, a reachable explicit `DINIT_SOCKET_PATH` selects dinit; otherwise the launcher prefers a reachable systemd user manager, then dinit, then direct execution.

For native launches with a supported account shell listed in `/etc/shells`, or in `/usr/share/defaults/shells` when `/etc/shells` is not readable, `start-umbriel` first enters that shell as a noninteractive login shell. This loads exported values from shell-specific login files such as zsh's `~/.zprofile`, while interactive files such as `~/.zshrc` remain outside the session startup path. The direct fallback inherits that environment after discarding graphical variables owned by the new session.

An external service manager can invoke `start-umbriel` as its service process. That fast path does not enter the login shell and instead preserves the manager-provided environment.

A desktop package can register its own session without changing `umbriel.service`. Preserve the relative `start-umbriel-desktop` symlink to `start-umbriel`. The desktop entry starts a runner without arguments. In this mode the runner must replace itself with `exec start-umbriel-desktop ID /absolute/path/to/runner`. Starting the launcher as a child changes its PID, so it cannot recognize that systemd already started the service. Use an ASCII lowercase letter followed by up to 62 lowercase letters, digits or underscores for `ID`. The name `umbriel` is reserved.

The launcher calls the runner back with two arguments: `systemd`, `dinit` or `direct`, then the absolute compositor path. The runner must `exec` that compositor, preserving its environment and file descriptors. The launcher supplies `UMBRIEL_DESKTOP_ID` and the packaged configuration path `UMBRIEL_DEFAULT_CONFIG`. The runner can set `UMBRIEL_DESKTOP_CONFIG` to an absolute fallback configuration, for example one that includes `$UMBRIEL_DEFAULT_CONFIG` and changes only the desktop shortcuts. The session publishes `XDG_SESSION_DESKTOP=ID` and `XDG_CURRENT_DESKTOP=ID:umbriel`.

On systemd, ship `umbriel@ID.service` with the readiness and target dependencies of `umbriel.service`. Its `ExecStart` must run the same runner without arguments. Order desktop services after the compositor and bind their lifetime to that instance. On dinit, supply `ID-desktop` with `depends-on: umbriel`. The launcher starts it after readiness and stops it at logout. For direct launches the runner can use `-s` to start the desktop after readiness.

The systemd-managed path imports the resulting login environment, including `PATH`, then starts `umbriel.service`. Login-profile values take precedence over variables with the same names generated from `environment.d`, while values present only in the user manager remain available. The service uses `Type=notify` and queues `umbriel-session.target` and `graphical-session.target` in the initial startup transaction, ordered after the compositor. Umbriel waits for publication of its graphical session variables and validated `[environment]` assignments to the systemd user manager before sending `READY=1` and launching configured startup commands. The graphical and IPC sockets are available before readiness is reported. Services ordered after `graphical-session.target` therefore wait for the published environment without requiring portal service overrides. A failed environment import prevents the managed compositor from reporting ready. The imported login-environment values are also copied to traditional D-Bus activation. Arbitrary configured values are not copied there. Imported login-environment and configured values remain in the user manager for its lifetime. User quits in the packaged `umbriel.service` activate `umbriel-shutdown.target` before the compositor exits. The service is ordered before `graphical-session.target`, so session services stop first. If shutdown control is unavailable or the request fails, the compositor terminates directly. The launcher also activates the shutdown target and removes the graphical variables after Umbriel exits.

In a systemd-managed native session, Umbriel creates a separate transient scope under `app.slice` for the `-s` startup command and every autostart, event hook, and `spawn` command. Each scope is part of `umbriel-session.target` and bound to the systemd unit that owns the compositor, normally `umbriel.service`. Each scope is ordered after its owner so the application stops before the compositor. An application gets 5 seconds after `SIGTERM` to exit before systemd sends `SIGKILL`, so an unresponsive application cannot stall logout. Stopping either one, or an unexpected compositor exit, cleans up the scope, including when session-target activation fails. An application failure or OOM kill does not propagate in the other direction, so it cannot stop `umbriel.service`. `systemd-run` waits for scope creation before it replaces itself with the command. If isolation cannot be confirmed, the command is aborted instead of running inside `umbriel.service`. Direct and nested sessions launch the same commands as ordinary compositor children.

The dinit user service files install under `lib/dinit.d/user`; distributions with another service search path must place them accordingly. This integration requires dinit 0.23 or newer for dependency failure reporting. The launcher warns and omits inherited entries that exceed the control protocol's 1021-byte limit for `NAME=value`, removing any older dinit value for the same name. The full inherited environment still reaches the compositor and D-Bus activation. Other import failures remain fatal. `umbriel` is a triggered service that depends on the distribution's `dbus` user service. `start-umbriel` starts `dbus`, then runs the compositor as its own child, so the compositor and its applications stay in the login session that logind and polkit track. The launcher passes a FIFO in `UMBRIEL_DINIT_READY_FD`; Umbriel consumes that descriptor, makes it close on exec, publishes the session environment to dinit and D-Bus, and then writes its readiness line, after which the launcher triggers `umbriel`. Failed publication fails startup. `umbriel-session` groups enabled services; each session service must depend on `umbriel` to get readiness and shutdown ordering. Session services run where the user manager runs, which is outside the login session with turnstile and elogind, so polkit does not grant them active-session authorizations. User quits ask dinit to stop `umbriel` and its dependents; the launcher then stops the compositor, and kills it if it has not exited after 5 seconds. The launcher also handles compositor failure and interrupted startup, and clears graphical manager and D-Bus activation variables afterwards. No user service manager is started automatically.

dinit-managed autostart and `spawn` commands use direct child processes in the compositor's process group, which `start-umbriel` creates with `setsid` when it is available. A managed stop signals that group; there is no application scope isolation or guarantee that detached or uncooperative descendants, or applications left by a compositor crash, will be terminated. Background services requiring supervised cleanup should run as dinit services depending on `umbriel`. Explicit launcher arguments and nested launches retain direct execution.

No display manager or desktop shell is required by Umbriel itself. It can be paired with [Noctalia](https://github.com/noctalia-dev/noctalia) for panels, notifications, launching, locking, and other desktop-shell services, [noctalia-greeter](https://github.com/noctalia-dev/noctalia-greeter) as the display manager (using greetd), and [xdg-desktop-portal-umbriel](https://github.com/noctalia-dev/xdg-desktop-portal-umbriel) for portal screen capture and sharing.

## Contact

- Issues: <https://github.com/noctalia-dev/umbriel/issues>
- Discord: <https://discord.noctalia.dev>
