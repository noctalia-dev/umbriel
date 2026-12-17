# Glass prototype TTY session

From the repository, log out of the current desktop, switch to a TTY (for example Ctrl+Alt+F3), log in as your normal user, and run:

```sh
cd /path/to/umbriel
./tools/glass-session
```

The launcher uses `build-debug/umbriel` through the installed `start-umbriel` and systemd session service, retaining production portal startup, autostart, locale, and shutdown behavior. It refuses to replace a running desktop. A temporary service override is removed when the session exits; the next normal login uses the installed compositor. No production configuration is rewritten.

The editable session config is `build-debug/glass-session/config.toml`. It includes the current production `~/.config/umbriel/config.toml` and its Noctalia files, followed by a private `glass-session` preset and rules for Foot, Kitty and Rummage. Keybinds, outputs, scale, input, theme, and autostart therefore follow production changes. The overrides are the demonstration glass rule, translucent title bars for Foot and Kitty, and `effects.in_capture = true`. The glass preset also opts into a shared title-bar/client backdrop with a subtle separator: its bevel follows the whole frame rather than the internal seam. After rebuilding the compositor for this feature, log out and use this launcher again; shader/config reload alone cannot update a running compositor binary. Edits to included production files still affect production; put session-only overrides in this wrapper config. Check it without starting a session:

```sh
./tools/glass-session --check
```

Inside the prototype, open a controlled test terminal:

```sh
./tools/glass-session --foot
```

This requests a 960×600 Foot window with app ID `foot-glass-test`, production font and colours, and alpha `0.05` in both colour modes. The current production Foot config has alpha `0.25`; normal terminals retain that setting. The compositor rule uses `blur_ignore_alpha = 0.01`, radius 10, and no native borders. Layout constraints can change the requested size; float/resize the test window for comparisons.

Title-bar overlays match the configured terminal backgrounds: Foot uses `#2A1150` at 25%, Kitty uses `#08080A` at 2%, and the controlled Foot test uses `#2A1150` at 5%. Both focused and unfocused bars use the same overlay. These defaults come from `examples/effects/backdrop/glass/foot.toml` and are copied into the session config on its first launch; edit the session config when changing the terminal background or opacity. The test app ID keeps its 5% rule separate from normal Foot windows.

The prototype binary is prepended to the compositor's inherited `PATH`. A login shell may change `PATH` again; use the explicit binary for unambiguous inspection:

```sh
./build-debug/umbriel effects --json
./build-debug/umbriel windows --json
./build-debug/umbriel effect-frames --json
grim /tmp/glass-session.png
journalctl --user -u umbriel.service -b
```

Move and resize the test terminal over gradients, colour boundaries and thin lines, and inspect at your production output scale. To rerun the reproducible GPU comparison from this session:

```sh
nix develop --command bash tests/glass/compare.sh /tmp/umbriel-glass-session
```

That benchmark uses an isolated renderer; its timings are not measurements of the interactive desktop. See `docs/design/glass-backdrop.md` for comparison methodology and existing results. `grim` captures the live desktop, including the prototype glass.

If the launcher is killed with SIGKILL, its runtime override can remain until reboot. After logging out, remove only `$XDG_RUNTIME_DIR/systemd/user/umbriel.service.d/zzzz-glass-prototype.conf` and run `systemctl --user daemon-reload` before a production login.

For an automated comparison against live and cached native blur, see [the TTY benchmark](glass-benchmark.md). It shares this launcher's TTY checks and lock, but runs directly with a private runtime directory to exclude desktop services from the measurements.
