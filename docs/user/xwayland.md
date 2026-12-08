# X11 applications

Umbriel runs X11 applications through its built-in Xwayland. Xwayland starts when the first X11 application connects, and Umbriel sets `DISPLAY` for everything it launches. No setup is needed beyond having `Xwayland` installed and on `PATH`.

The `xwayland*` keys under [`[general]`](configuration.md#general) control it: turning it off, sharp rendering on scaled outputs, XSETTINGS, and the [X11 primary monitor](configuration.md#x11-primary-monitor). X11 windows report `xwayland: true` in `umbriel windows --json`, and [window rules](window-rules.md) match them like native windows. Desktop input requested by X11 applications, such as Steam's controller mappings, is covered in [X11 desktop input](security.md#x11-desktop-input).

## Using xwayland-satellite instead

Use the built-in Xwayland unless an application really needs [xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite). Umbriel needs no special support for it: satellite runs its own Xwayland and connects to Umbriel as an ordinary Wayland client.

> [!WARNING]
> X11 applications running through xwayland-satellite or any other external Xwayland are unsupported. Reproduce a problem with the built-in Xwayland before reporting it; reports that only occur outside it will be closed.

Start it on a display number of its own, then point applications at that display:

```sh
xwayland-satellite :12 &
DISPLAY=:12 xeyes
```

The built-in Xwayland stays available on its own display, so both can run side by side. To use satellite for every X11 application, turn the built-in one off and restart Umbriel:

```toml
[general]
xwayland = false
autostart = ["xwayland-satellite :12"]
```

With the built-in Xwayland off, Umbriel removes `DISPLAY` from the applications it launches, and `DISPLAY` cannot be set in [`[environment]`](configuration.md#environment). Set it in the command instead, for example `spawn DISPLAY=:12 steam`, or export it in your shell profile for terminals.

Started outside the session, from a TTY, SSH, or a service, satellite also needs `WAYLAND_DISPLAY`. Run `echo $WAYLAND_DISPLAY` inside the session to find the name, usually `wayland-0`:

```sh
WAYLAND_DISPLAY=wayland-0 xwayland-satellite :12 &
```

### What changes

Umbriel sees satellite's windows as native Wayland windows owned by satellite, so its X11 handling no longer applies to them:

- `xwayland_native_resolution`, `xwayland_xsettings`, and `xwayland_primary_output` have no effect.
- `umbriel windows` reports `xwayland: false` and satellite's process ID.
- `window-kill` stops satellite, closing every X11 window it hosts.
- X11 desktop input requests do not reach Umbriel's permission prompt.

Check app IDs with `umbriel windows` before writing window rules for these applications.
