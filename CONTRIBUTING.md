# Contributing

This file collects contributor-facing details for Umbriel: design goals, stack notes, testing, contribution rules, code style, source layout, commits, and debugging helpers. Umbriel shares its conventions with [noctalia](https://github.com/noctalia-dev/noctalia): same team, same style. If in doubt, match what noctalia does.

For dependencies and normal build commands, start with [building from source](docs/user/building.md). For what the project accepts and declines, read [SCOPE.md](SCOPE.md): it is the reference used when triaging feature requests and unsolicited pull requests.

## Design Principles

- Thin layer over wlroots 0.20 + `umbrielfx`: lean on the libraries, do not reimplement them.
- Domain-oriented C++23: one domain per directory, headers beside their sources, and `src/` as the include root.
- Effects (blur, shadows, rounded corners, animations) go through `umbrielfx`; new visuals land there rather than as ad-hoc scene hacks.
- Mechanism and policy stay separate. Example: `View::applySeatFocus` is mechanism; focus policy lives in `FocusManager::focusView`.
- Keep the compositor event loop single-threaded. `ApplicationLauncher::spawn` relies on that property to make its `fork` and environment setup safe.
- Packaging targets Nix first, plus plain system packages via pkg-config.

## Stack

Direct project dependencies. Transitive dependencies are owned by their providing system packages.

| Layer                   | Library                                                                                                                                                                                                                                                         |
| ----------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Compositor framework    | `wlroots-0.20`                                                                                                                                                                                                                                                  |
| Scene graph and effects | `umbrielfx` (blur, shadows, rounded corners; maintained in-tree)                                                                                                                                                                                                |
| Wayland core            | `wayland-server`, `wayland-client`, `wayland-protocols`, `wayland-scanner`                                                                                                                                                                                      |
| Input                   | `libinput`, `xkbcommon >= 1.10.0`, `libeis >= 1.3`, test-only `libei >= 1.3`, `libsystemd` or `libelogind` (optional at runtime for the systemd-localed keymap and logind lock status)                                                                          |
| Graphics                | `pixman`, `libdrm`, `libpng`, OpenGL via wlroots                                                                                                                                                                                                                |
| Text                    | `cairo`, `pangocairo`                                                                                                                                                                                                                                           |
| Memory allocation       | `jemalloc` (optional, glibc)                                                                                                                                                                                                                                    |
| Config                  | `tomlplusplus`                                                                                                                                                                                                                                                  |
| JSON (IPC)              | `nlohmann/json`                                                                                                                                                                                                                                                 |
| Xwayland                | wlroots' Xwayland server (`Xwayland` spawned on demand), `xcb`, `xcb-icccm`, `xcb-ewmh`, `xcb-shape`, `xcb-randr`; test-only `xcb-present`, `xcb-render`, `xcb-xfixes`, `xcb-xinput`, and `xcb-xtest` (every xcb library is omitted with `-Dxwayland=disabled`) |

## Development Commands

The README covers routine builds and running Umbriel. Contributor checks and specialized builds use:

| Command                          | Purpose                                                                                                                                                    |
| -------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `just configure <mode> [prefix]` | Create or reconfigure a build directory and symlink `compile_commands.json` to it                                                                          |
| `just asan`                      | Build with AddressSanitizer (see [AddressSanitizer](#addresssanitizer))                                                                                    |
| `just run <mode> [startup]`      | Build and run a nested session, optionally spawning a command                                                                                              |
| `just test`                      | Run the Meson test suite: unit tests plus the umbrielfx suites                                                                                             |
| `just gpu-test`                  | Run GPU-dependent renderer and capture checks; they need a DRM render node, so `just test` does not cover them                                             |
| `just check [filter ...]`        | Run the headless compositor harness (`tests/harness/check.sh`): every check, or the ones whose names contain a fragment. See [Tests](#tests)               |
| `just check-stress <name> [n]`   | Run `n` copies (default 32) of one harness check at once, to expose races that load reveals                                                                |
| `just check-names`               | List every harness check name. Builds nothing                                                                                                              |
| `just lint [file ...]`           | Build the compositor, unit tests, and harness clients, then run clang-tidy on everything or only the given files                                           |
| `just warnings`                  | Optimized build of everything, tests included, with warnings as errors; catches GCC warnings that `-O0` debug builds never report                          |
| `just check-deps [--update]`     | Check dependencies between source directories against the layers and the recorded baseline; `--update` rewrites it                                         |
| `just format`                    | Format code (`just format-code`: the C++ and umbrielfx C sources, tests, and GLSL shaders, including `examples/effects`) and Markdown (`just format-docs`) |
| `just format-docs-check`         | Report tracked Markdown and MDX files that `just format-docs` would change                                                                                 |
| `just install`                   | Build a release binary and install it with `meson install`                                                                                                 |
| `just clean <mode>`              | Remove a build directory                                                                                                                                   |
| `just rebuild <mode>`            | Clean and rebuild a build directory                                                                                                                        |

Set installation paths with `just configure <mode> <prefix>` before building. Build and install recipes reuse Meson's stored prefix. Their automatic configure call does not forward `prefix=...` overrides. For the system-wide prefix, build as your user and install with `sudo meson install -C build-release --no-rebuild`; `just install` also runs the release build and is suitable without sudo for a writable prefix.

The Nix development shell (`nix develop`) includes the clients and command-line tools the test suite uses.

## Tests

```
tests/unit/             C++ unit tests, one binary each, listed in the `unit_tests` table of tests/meson.build
tests/harness/checks/   harness checks, one script per behavior, in topic directories
tests/harness/clients/  Wayland helper clients the checks drive
tests/harness/lib.sh    shared helpers; a check sources it with `source "$UMBRIEL_HARNESS_LIB"`
tests/harness/check.sh  the harness runner; its comments document the `# harness:` header directives
```

### Before adding a test

The harness has hundreds of checks, and every new file boots its own compositor in every future run. Reuse comes first:

1. **Pick the cheapest tier.** Anything computable without a compositor (layout arithmetic, config resolution, parse results) belongs in `tests/unit`. A harness check that re-derives a unit-tested value costs a compositor and fails twice for one bug. Keep checks for what only a live compositor shows: a real client's first configure, a reload reaching a mapped workspace, pixels landing where the geometry said.
2. **Search.** `just check-names | grep <topic>`, then grep `tests/harness/checks/` for the IPC command, config key, or helper client the behavior involves.
3. **Extend.** If a check already builds the scenario, add the assertion there. If a helper client almost does what you need, give it an option instead of writing a new one.
4. **Only then add a check**, filed under the behavior it asserts rather than what it sets up (a scratchpad focus regression goes in `focus/`), and named without repeating its topic (`scratchpad/named`, not `scratchpad/named_scratchpads`). Topics: `session`, `protocol`, `layout`, `workspace`, `scratchpad`, `transient`, `rule`, `overview`, `drag`, `focus`, `input`, `output`, `render`, `effect`, `animation`.

Checks run in parallel, so the suite takes as long as its slowest check. Extend a check while it stays within a few seconds; split it once it grows past that. A full run names every check over `CHECK_BUDGET` (default 8s).

A unit test gets `umbriel_pure_dep`, plus `umbriel_core_dep` in the third field of its `unit_tests` row when it needs compositor code. A test missing from that table is never built.

### Harness rules

Each check runs against its own contained headless instance that starts pristine: harness default config in `$UMBRIEL_CONFIG`, no windows, overview closed, workspace 1 focused, one output, no Xwayland, no config watcher, and a keyboard-only helper connected. The harness tears the instance down afterwards.

- **Pass plainly.** A check passes in a plain `just check` run with no environment overrides, and through `just check-stress <name>`.
- **No cleanup.** Append the config you need, spawn what you need, assert. Do not restore config, close the overview, switch back to workspace 1, or reap clients. A check that needs a different compositor lifecycle boots and tears down a private instance, as `session/quit` does.
- **Stay contained.** The check body already runs with `XDG_RUNTIME_DIR` and `WAYLAND_DISPLAY` pointing at its instance; never re-apply them or `-u DBUS_SESSION_BUS_ADDRESS` per command. Never use a machine-wide resource a parallel check could share: a fixed port, a path outside `$UMBRIEL_RUNTIME_DIR`, `pkill` by name.
- **Never keep `$!` from a backgrounded shell function.** It is the subshell's pid, not the client's. Background the client binary directly.
- **Never wait on the wall clock.** `umbriel settle` replies once animations, arranges, configures, and frames have all settled. For mid-animation samples, `umbriel clock-freeze` and `umbriel clock-advance <ms>` drive the animation clock (`animation/builtin_window_styles`). Poll a client's log or IPC state for anything a client does. A surface commit draws no reply, and `settle` can answer before the compositor has read it, so a check that turns on a commit a popup makes (or stops one) has the client ask for a frame callback on a mapped surface and waits for that line: the compositor can only honour the callback after dispatching everything the client sent before it (`popup_client` answers a `sync` line with `frame`). `pointer_hold`, `pointer_step`, and `pointer_release` in `lib.sh` keep input held across screenshots (`drag/overhanging_card`). `check.sh` rejects a `sleep` of 0.2s or more outside a polling loop unless the line ends with `# real time: <reason>`. `windows --json` reports layout targets, not what has been drawn.
- **Read pixels with `$UMBRIEL_PIXEL_PROBE`** (`count`, `bbox`, `mean`, `max`, `pixel`, `size`), on the values `grim` encodes, without colourspace conversion.
- **Declare non-default instances in the header:** `# harness: outputs=N`, `xwayland=true`, `config-watch=true`, `keyboard=none`, `xcursor-theme=true`, and the others `check.sh` documents. Without the watcher, apply config with `umbriel msg config-reload`.

A check that stops making progress is killed after `CHECK_TIMEOUT` (default 120s). A failing check prints its whole output and keeps its runtime directory (compositor log, config, client logs); `-v` keeps the output of passing checks too. `-j N` or `CHECK_JOBS` sets parallelism, and `just mode=asan check <name>` selects another build directory.

Test targets exist only where the `tests` option resolves to enabled (`auto`: unsanitized debug builds), and checks need the `harness` option (`auto`: debug and asan builds). `just test`, `gpu-test`, `check`, `check-stress`, and `lint` enable `tests` on whichever build directory they select, and `gpu-test`, `check`, and `check-stress` also enable `harness`, so they work in every mode.

### Writing regression checks

- Before relying on a new or materially changed check, temporarily break the behavior it covers and confirm the check fails for the intended reason.
- Prefer assertions that observe a specific transition over end-state assertions that can pass through an unrelated fallback.
- Scratch probes, measurements, and bug reproductions stay out of `tests/harness/checks/`. Run them from a temporary path and delete them once they have served their purpose.
- A check that pins wording, an implementation detail, or incidental behavior is deleted, not re-pinned to the new text.

### What the harness cannot cover

Rendering, layout, animation, Wayland lifecycle, and compositor integration changes also deserve a functional or visual check in a running Umbriel session when practical. Do not write brittle pointer-event or mock-based tests to avoid that check. Two known limits:

- `zwlr_virtual_pointer_v1` cannot generate touchpad gesture events, so changes to gesture state or gesture feel need a real input device in a running session.
- The harness `layer-client` maps a real exclusive zone (see `layout/struts`). Extend it for layer arrangement and usable-area changes; interaction with real bars and panels still needs a running session.

Global shortcut approval uses backend-boundary input devices in a private headless compositor: `bash tests/global_shortcuts.sh build-debug`. The public frontend check is `bash tests/global_shortcuts_portal.sh build-debug ../xdg-desktop-portal-umbriel/build-debug /path/to/xdg-desktop-portal`. Build both repositories with their test clients first. These checks need `jq`, `dbus-daemon`, `dbus-send`, and `xdg-permission-store` beside the supplied frontend executable.

The public check covers binding, activation, ownership and promotion, cancellation and teardown, restart persistence, cache-write failures, and revocation. See the portal's [GlobalShortcuts verification](../xdg-desktop-portal-umbriel/README.md#globalshortcuts-verification) for build commands and coverage. Both checks use private state and services; failed runs retain their logs, and `UMBRIEL_SHORTCUTS_KEEP_LOGS=1` also retains successful runs. A visual check in a nested desktop additionally needs its window focused in the parent compositor.

## Releases and signing

`VERSION` is the canonical build version and Meson reads it directly. The release tag must be `v` followed by that exact version. Release tags must be annotated OpenPGP-signed tags made by a maintainer in [MAINTAINERS.md](MAINTAINERS.md). Valid signing subkeys bound to a listed primary fingerprint are accepted. A signed commit with a lightweight tag does not satisfy this policy.

Merge the release workflow, verifier and signing policy into the default branch before releasing. After committing the intended version, create, verify and push the signed tag locally:

```sh
version=$(<VERSION)
git -c gpg.format=openpgp tag -s "v$version" -m "Umbriel v$version"
git verify-tag "v$version"
git push origin "v$version"
```

The verification job reads `MAINTAINERS.md`, `.github/release_keys/` and the verifier from the default branch, independently of the tagged source. It checks the signature, tag name, version and triggering commit before publication. The publication job checks out that verified commit and refuses a changed remote tag object before creating the GitHub release with generated notes. The workflow never creates or moves tags. The `gh release create --verify-tag` option checks tag existence; the separate verification job checks the OpenPGP signature.

Store exactly one armored public key per maintainer at `.github/release_keys/<lowercase-primary-fingerprint>.asc`. Public-key fingerprints must match the full primary fingerprints in `MAINTAINERS.md`. Verification uses a temporary keyring, requires no maintainer private key in CI and retrieves no keys from a keyserver. Invalid, missing, expired, revoked or unapproved tag signatures stop publication. The Release signing checks workflow validates the public-key policy on pull requests and pushes to main or master, including Markdown-only policy changes.

To add, rotate or remove a key, update the maintainer table and public key files together. Sign that change's commit with a previously approved key as required by `MAINTAINERS.md`, and have reviewers check it against the previous list. A newly added key cannot authorize its own addition. Current default-branch policy also governs reruns of older releases.

Run the public-key check locally with Python 3 and GnuPG:

```sh
python3 .github/workflows/scripts/verify_release_tag.py check-policy --policy .
```

This step enforces tag signatures. Archive signing remains separate under the policy in `MAINTAINERS.md`.

## Contribution Rules

### One change per pull request

Keep each pull request to a single feature, fix, or refactor. Unrelated changes, including drive-by cleanups and formatting of untouched code, go in separate pull requests so each can be reviewed and reverted on its own.

### Architecture and ownership

Each `src/` directory owns one domain, and each piece of state has exactly one owning class. Dependencies point upward through these layers; a directory includes its own layer and the ones before it: `core`, then `config`, `scene` (overlays never decide input policy), `layout`, then `layer`, `lock` and `xwayland`, then `view`, `workspace`, `overview` and `focus`, then `output` and `input`, then `server` (composition and wiring), and finally `src/main.cpp` and `cli`. These rules are binding:

- Put a behavior in the class that owns the state it changes. Input handlers, frame code, and IPC report what happened; the owner decides what it means.
- `Server` composes and wires components and holds none of their policy. A feature that needs state from several components gets a component of its own.
- Do not add a `Server` accessor that exposes a component so callers can apply policy to it. Add a method to the owning component, or create the owner when none exists.
- A view reads its workspace's state, but placement changes (layout membership, column extent, when to arrange) go through `Workspace`. Changes to the view's own facts that the arrangement reads are reported through `View::placementFactsChanged`.
- A pattern that exists nearby is not evidence that it is right. Check it against these rules before copying it.
- `just check-deps` fails on an include of a higher layer, on a new dependency between `src/` directories, and on a file outside `src/server/` that includes `server/server.h`. The baseline cannot allow the first. Remove dependencies freely and run `just check-deps --update`. Adding one requires updating `.github/workflows/scripts/dependency-baseline.txt` in the same pull request and explaining in its description why the dependency belongs there.

### Configuration changes are clean cutovers

Never add deprecated keys, migration readers, compatibility aliases, shims, or silent fallbacks to old names or forms. Removed configuration becomes unknown through normal validation. Alternate vocabulary is allowed only as a deliberate, documented first-class interface, never as compatibility behavior.

### User documentation

User documentation ([`docs/user/`](docs/user/) and [`examples/config.toml`](examples/config.toml)) covers what a user configures or invokes: config keys, actions, IPC, and the behavior a user must know to use them. Update it in the same change when one of those is added, removed, renamed, or changes meaning. Bug fixes that make behavior match what users already expect, edge cases, and internal mechanics need no user documentation.

### Comments and documentation

Comments and documentation explain what the code currently does and any non-obvious constraint a reader needs. Do not narrate history, migrations, rejected alternatives, or "why we don't do X"; git holds that. This applies to Markdown, `meson.build`, and code comments alike. If a comment is longer than the code it describes, cut it down.

A subtle constraint (an ordering, a workaround, a bug that must not come back) is a short comment at the code that enforces it, naming the test that pins it. There is no design-notes directory.

## Code Style

This project uses [clang-format](https://clang.llvm.org/docs/ClangFormat.html) for formatting, with the same `.clang-format` as noctalia-shell (LLVM base, 2-space indent, 120 columns, left pointer alignment, regrouped includes). The same file covers the umbrielfx C sources and the GLSL shaders (`.frag`, `.vert`, `.glsl`). Wrap hand-aligned tables such as matrices in `// clang-format off` and `// clang-format on`. Run `just format` before committing.

Markdown and MDX files are formatted by `tools/remark/format.mjs`, which parses them with the same remark plugins as the docs site (MDX, GFM, directives, custom heading ids, frontmatter) plus math, so it reads every file as the site and GitHub render it. Its dependencies are pinned in `tools/remark/package-lock.json`; the docs recipes need Node.js and npm and install them into `tools/remark/node_modules` on first use. Do not hard-wrap prose: the formatter writes each paragraph, list item, and table cell on one line, keeping GitHub alert markers (`> [!NOTE]`) on their own line. It refuses to write a result whose parsed document differs from the input beyond whitespace. CI runs `just format-docs-check`.

Static analysis uses [clang-tidy](https://clang.llvm.org/extra/clang-tidy/) with the same `.clang-tidy` check set as noctalia-shell. Run `just lint` (warnings are errors). Prefer the modern idioms the checks enforce: `auto`, ranges, `std::print`/`std::format`, `make_unique`, scoped locks, no C-style casts, uppercase literal suffixes (`1.0F`).

`just configure <mode>` creates a root `compile_commands.json` symlink to the selected Meson build directory, so clangd and clang-tidy see the build you are working in.

The repo also includes `lefthook.yml`. Run `lefthook install` to install the pre-commit hook; it runs `just format-code` when C, C++, or shader files are staged and `just format-docs` when Markdown or MDX files are staged, then refreshes the git index for tracked formatting changes.

### Naming Conventions

|                        | Convention           | Example                    |
| ---------------------- | -------------------- | -------------------------- |
| Files                  | snake_case           | `session_lock.cpp`         |
| Directories            | snake_case           | `input/`, `workspace/`     |
| Types / Classes        | PascalCase           | `SessionLock`              |
| Functions / Methods    | camelCase            | `focusView()`              |
| Variables / Parameters | camelCase            | `startupCmd`               |
| Private members        | m_camelCase          | `m_sceneTree`              |
| Constants              | k-prefixed constexpr | `kLayerCount`              |
| Enumerators            | PascalCase           | `FocusReason::Directional` |
| Macros                 | SCREAMING_SNAKE_CASE | `UMBRIEL_VERSION`          |

clang-format inserts braces around every control statement body and clang-tidy enforces the naming table for enumerators and private members.

Scoped enums (`enum class`) use an explicit `std::uint8_t` underlying type where it makes sense.

Getters are the noun, without a `get` prefix: `toplevel()`, `mapped()`, `workspace()`.

Use `[[nodiscard]]` only where ignoring the result is likely a bug: a call with side effects that reports failure or hands back something the caller must own, consume or keep (a token, id or claimed node), and `&&` builders. Mark result and status types with `struct [[nodiscard]] Name` instead of each function that returns them. Getters and pure functions go without it.

### Configuration vocabulary

|                                     | Convention | Example                                           |
| ----------------------------------- | ---------- | ------------------------------------------------- |
| TOML keys                           | snake_case | `scroll_step`, `click_method`                     |
| Enumerated values Umbriel defines   | snake_case | `top_left`, `button_areas`, `on`                  |
| Action and IPC identifiers          | kebab-case | `window-close`, `layout-scroll-left`              |
| Identifiers owned by another system | verbatim   | `variant = "altgr-intl"`, output `DP-1`, `app_id` |

If the reader checks a value against a list, the value is ours and gets our spelling. `click_method` is one: libinput offers only a C enum, and its own tools disagree anyway (`list-devices` prints `button-areas`, `debug-events` accepts `buttonareas`).

If the value goes to another library untouched, keep that library's spelling.

### wlroots patterns

- Headers use `#pragma once`.
- Forward-declare `wlr_*` structs in headers; include the wlroots headers only in the `.cpp`. Wrap C includes in `extern "C" { ... }` when the header is not already C++-safe.
- Wire wlroots signals with the paired-handler pattern: a `static void onEvent(wl_listener*, void*)` trampoline that recovers `this` via `wl_container_of` and forwards to a `void handleEvent()` member. Store the `wl_listener` as an `m_event{}` member.
- Include ordering follows clang-format regrouping: project `"..."` headers first, then system `<...>` headers.

### Compositor invariants

- Output and layout geometry are logical coordinates. Never derive compositor geometry from physical pixel dimensions on a scaled output.
- Fixed-vocabulary TOML sections use `Section` readers (`src/config/section.h`). When direct boolean parsing is required, check `is_boolean()` before calling `value<bool>()`. Claim every recognized key before semantic validation can return or continue, so valid keys are never reported as unknown.

## Pull Request Template

Pull request descriptions are checked automatically when they are opened, edited, reopened, or marked ready for review. Keep the `## Summary`, `## Motivation`, `## Type of Change`, `## Testing`, and `## Checklist` headings and the Checklist wording from [`.github/PULL_REQUEST_TEMPLATE.md`](.github/PULL_REQUEST_TEMPLATE.md). The remaining sections are context only: fill them in, leave them empty, or delete them. In Type of Change, keep only the lines that apply.

Draft pull requests may leave checkboxes incomplete. Before marking a pull request ready for review, check exactly one change type other than Breaking change (add Breaking change alongside it when it applies), and check every item in the Checklist section. A pull request that is missing required template structure is commented on and converted back to a draft; add the missing content and mark it ready for review to run the check again. The check never closes a pull request.

## Project Layout

```text
src/
  main.cpp
  wlr.h
  server/     display, backend, scene, protocol wiring, focus, and IPC
  output/     per-output lifecycle and frame commits
  input/      seat, keyboard, cursor, gestures, constraints, and IME relay
  view/       XDG toplevels and popups, window rules, and decoration
  layer/      layer-shell surfaces and the shell material backings drawn for them
  lock/       ext-session-lock surfaces
  xwayland/   Xwayland server, X11 window lifecycle, override-redirect windows
  workspace/  per-output workspaces and scratchpads
  layout/     scrolling, dwindle, master, and floating layouts, insert and drop targets
  overview/   overview lifecycle and presentation
  focus/      which window holds the keyboard, and what input at a point reaches
  scene/      blur, shadows, text, banners, and internal overlays
  config/     TOML parsing, resolution, reloads, and diagnostics
  core/       animation, logging, process, and resource helpers
  cli/        runtime inspection and command-line entry points
umbrielfx/    in-tree scene graph and GLES2 renderer (C, hard fork of SceneFX)
protocols/    vendored Wayland protocol XML
data/         session desktop entry
nix/          package and system integration modules
```

Conventions:

- `src/` is the include root; headers live next to their sources.
- Each directory owns one domain. Add new sources to the matching directory and register them in `meson.build`.
- Vendored Wayland protocol XML lives in `protocols/` and is code-generated via `wayland-scanner` in `meson.build`.
- User-facing configuration documentation lives in [`docs/user/`](docs/user/); see [User documentation](#user-documentation). The reference pages are linked from [`examples/config.toml`](examples/config.toml) and the [README](README.md#configuration).

## umbrielfx

`umbrielfx/` is a hard fork of [SceneFX](https://github.com/wlrfx/scenefx), built by `subdir('umbrielfx')` from the root `meson.build`. Edit it like any other directory and commit alongside the compositor change that needs it. Never rebase it onto upstream SceneFX.

It is C compiled against wlroots' private struct layouts (`-DWLR_PRIVATE=`), so its compiler flags stay on its own target and never reach the compositor's C++23 units. Public headers are `umbrielfx/include/umbrielfx/`; private ones live in `umbrielfx/internal/` and stay off the compositor's include path. See [`umbrielfx/README.md`](umbrielfx/README.md).

It extends wlroots' scene structs, so a scene node is only valid if umbrielfx allocated it. Every scene helper that creates or destroys nodes therefore lives in `umbrielfx/types/scene/`, including the thin wrappers taken from wlroots (`surface.c`, `subsurface_tree.c`, `xdg_shell.c`, `layer_shell_v1.c`, `drag_icon.c`, `output_layout.c`). Never call a scene helper from `libwlroots`: it allocates a wlroots-sized node that umbrielfx then reads past the end of. Distributions that link wlroots with `-Bsymbolic-functions` (Debian, Ubuntu) bind those calls inside `libwlroots`, so nothing but `umbrielfx_scene_check_helpers()` catches it; it aborts startup if a helper resolves there.

- Every struct in `umbrielfx/include/umbrielfx/types/wlr_scene.h` that wlroots also declares stays a strict prefix extension: fields Umbriel adds go after every wlroots field, never interleaved. `umbrielfx/tests/abi.c` enforces this.
- The `wlr_scene_*`, `wlr_egl_*`, `wlr_color_transform_*`, and `wlr_matrix_*` symbols umbrielfx exports intentionally shadow `libwlroots`. Never rename them to an `umbrielfx_` prefix: calls under the wlroots names would then resolve to `libwlroots` and allocate wlroots-sized nodes that umbrielfx reads as larger ones.
- umbrielfx is pinned to one wlroots minor series. A wlroots bump means porting upstream `wlr_scene.c` changes by hand and re-reading the `wlr_scene.h` diff for new or moved struct fields.
- `types/scene/wlr_scene.c` stays the upstream wlroots scene graph plus the hooks umbrielfx needs. An umbrielfx-only subsystem goes in its own file under `types/scene/` (as `effects.c`, `clip.c`, `render_animation.c` and the others do), with private declarations in `internal/types/scene/`.

Its regressions run in their own suite:

```sh
just configure debug
meson test -C build-debug --suite umbrielfx
```

For a configured release build, enable tests first with `meson configure build-release -Dtests=enabled`.

Renderer ownership and descriptor stability need a real GPU, so that check is a tool rather than a suite entry: `umbrielfx-renderer-test` takes DRM render nodes as arguments, and `just gpu-test` passes every node the machine has. It then runs the checks in `tests/harness/gpu-checks/`, including scaled window capture through dmabuf buffers.

```sh
just gpu-test                 # every /dev/dri/renderD*
just mode=release gpu-test    # from another build directory
build-release/umbrielfx/umbrielfx-renderer-test /dev/dri/renderD128 /dev/dri/renderD129
```

Every selected node must open and initialize or the run fails. The EGL and scene ABI checks need no GPU access. The compositor's `backend-manager` test checks native startup and hotplug filtering with simulated device I/O, without taking control of a seat.

## Debugging

- Every build writes every level, debug included, to `$XDG_CACHE_HOME/umbriel/umbriel.log` (fallback `~/.cache/umbriel/umbriel.log`). The file is deliberately unfiltered (`src/core/log.cpp:270`); only the console honours the build's minimum level, which is debug for debug and ASan builds and info for release (`src/core/log.cpp:21-25`). So a release session still records debug diagnostics to the file while keeping stderr quiet. wlroots messages (`[wlr]`) are recorded from info up; set `UMBRIEL_WLR_DEBUG=1` before starting the compositor to include wlroots debug output as well. The first startup record includes the release version and commit revision, which helps identify the exact binary behind a report.

### AddressSanitizer

`just configure asan` creates `build-asan` as a debug build with `-Db_sanitize=address`. The recipes below enable the test targets in that directory on first use, so every workflow runs there:

```sh
just asan                     # build the instrumented binary
just run asan [startup]       # nested session under ASan
just test asan                # unit tests plus the umbrielfx suites
just mode=asan check [filter] # harness checks, one instrumented compositor per check
```

`b_sanitize` is a global Meson option, so umbrielfx's C sources are instrumented alongside the compositor and a report points into them with file and line. `just configure` also repoints the `compile_commands.json` symlink, so returning to unsanitized work needs `just configure debug`.

In asan mode those recipes prepend `abort_on_error=1:detect_leaks=0:halt_on_error=1` to `ASAN_OPTIONS`. A later key wins, so `ASAN_OPTIONS=detect_leaks=1 just mode=asan check overview/wheel` overrides one default and keeps the others.

Leak detection is off because Mesa leaks its EGL display setup on every renderer teardown, under `dri2_initialize` below `wlr_egl_create_with_drm_fd`: about 400 KB in 7900 allocations when the compositor exits, and 115 KB in the umbrielfx color tests. Left on, every harness check fails at teardown with `compositor exited with status 1` and the 14 color tests abort. Enable it for the one scope you are chasing a leak in, and read past the `libEGL_mesa` frames.

Reports go to stderr, which for `just run asan` is the parent terminal. Where stderr is not readable, as in a session started by a display manager, redirect them: `ASAN_OPTIONS=log_path=/var/tmp/umbriel-asan just run asan` writes `/var/tmp/umbriel-asan.<pid>` instead.

An ASan build still links `jemalloc` when it is installed, since `-Djemalloc` is independent of `b_sanitize`, but `libasan` precedes it in the link order and services every allocation. The `jemalloc: narenas=...` startup record in an ASan build therefore describes an allocator nothing uses; configure with `-Djemalloc=disabled` to drop it.

### Profiling

`tracy` mode is a release build with `-Dtracy=enabled`, debug info, and frame pointers, so Tracy's sampling can walk call stacks. It compiles the Tracy zones in umbrielfx's render pass and in the compositor's per-frame path; every other build mode compiles them to nothing.

```sh
just tracy                                     # build build-tracy/umbriel
just mode=tracy run                            # nested instrumented session
tracy-capture -o /tmp/umbriel.tracy -s 10 -f   # 10 seconds, overwrite
tracy-csvexport /tmp/umbriel.tracy             # name, counts, mean_ns, max_ns per zone
```

The client half of Tracy has to be built rather than installed. Both of its upstream build systems default `TRACY_ENABLE` and `TRACY_ON_DEMAND` to off, and distributions package those defaults, so the packaged `libtracy.so` links successfully and records nothing. `-Dtracy=enabled` probes for `___tracy_connected` and fails configuration rather than producing a silently empty trace. The GUI and the CLI tools can stay the packaged ones.

```sh
git clone --depth 1 --branch v0.14.1 https://github.com/wolfpld/tracy
cmake -S tracy -B tracy/b -GNinja -DCMAKE_BUILD_TYPE=Release \
      -DTRACY_ENABLE=ON -DTRACY_ON_DEMAND=ON \
      -DCMAKE_INSTALL_PREFIX="$HOME/.local" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build tracy/b && cmake --install tracy/b
```

That installs `libTracyClient.a`, which links statically, so the instrumented binary needs no library path at runtime. `tracy` mode adds `$HOME/.local/lib/pkgconfig` to the pkg-config path; put a `tracy.pc` there whose `Libs` is `-L${libdir} -lTracyClient` and whose `Cflags` points at `${prefix}/include/tracy`.

The zones cover `Output::handleFrame`, `flushDirty`, `render` (split into `buildState` and `commitState`), `AnimationClock::tick`, the overview's setup, and umbrielfx's render pass, with the GPU zone `fx_render_pass` spanning a whole pass. Every `wlr_scene_output_build_state` exit emits a frame mark, so a scanned-out frame shows a frame mark and no render-pass zones. `Output::handlePresent` plots `<output> present interval ms` and `<output> vblanks per present`; a step above 1 is a missed vblank. GPU zones need `EXT_disjoint_timer_query`.

Pick the workload for the question. An uncapped client's frame rate measures how fast Umbriel releases superseded buffers, not presentation, so:

- `vkmark --fullscreen --present-mode immediate`: the commit and buffer-release path. The absolute number is per-commit compositor CPU cost.
- `vkmark --fullscreen --present-mode fifo`: smoothness. Read frametime spread and missed frames; FPS pins to the refresh rate.
- A game: read Umbriel's cost from its zones, the game's from an external overlay. X11 clients' frame counters measure their swaps to Xwayland and do not compare with native ones. `vkcube` counts submissions, not presentations.

Run each with the panel hidden and visible; the pair shows whether the render list still holds one entry. A connected profiler makes the compositor render continuously, so take frame rates with it disconnected. A `fifo` run that does not pin to the refresh rate means the surface is culled and its buffers released immediately.

### Runtime inspection

The CLI doubles as a runtime inspection and IPC surface against a running compositor:

```sh
umbriel -v | --version            # print the release version and commit revision
umbriel config validate [-c <config>]  # check a config file without starting
umbriel config schema [--json]  # list every config key with its type and default
umbriel outputs                  # list connectors and modes
umbriel windows                  # list windows (focused *, urgent !)
umbriel focused-window           # print the focused window (app id and title)
umbriel effects                  # inspect effect programs, pools, and owner selections
umbriel workspaces               # list workspaces and their layouts
umbriel subscribe <events>       # stream events as JSON lines until closed
umbriel layers                   # list layer-shell surfaces
umbriel keyboard-layouts         # list configured keyboard layouts
umbriel msg --help              # list actions available to `msg` and keybinds
umbriel msg <action> [args...]   # send an action to the running compositor
```

`windows`, `focused-window`, `effects`, `workspaces`, `layers`, `outputs`, `keyboard-layouts`, and `msg` accept `--json` / `-j` for machine-readable output. `subscribe` is always JSON; see [docs/user/ipc.md](docs/user/ipc.md) for the families and payloads.

## Commits

Use [Conventional Commits](https://www.conventionalcommits.org/): `type(scope): imperative summary`, with lowercase types such as `feat`, `fix`, `refactor`, `chore`, `test`, or `docs` and a focused subsystem scope when it helps.

Default to the summary line alone. Add a body only when it carries information a reader would otherwise miss: a non-obvious root cause, a constraint that forced the approach, a behavior change users will notice, or a `Fixes #N` reference. Do not restate the diff or list touched files.

Commits are authored by the person who makes them, and that person is responsible for every line in them. Do not add credit trailers for tools (`Co-authored-by`, `Generated-by`, `Assisted-by`) or "Generated with" footers. Squash merges keep only the PR title and `Co-authored-by` lines, so CI checks those.
