# Architecture and ownership

Each `src/` directory owns one domain (see [Project Layout](../../CONTRIBUTING.md#project-layout)). Each piece of state has exactly one owning class, and the behavior that decides what happens to that state lives in that owner, not in the code where an event happens to arrive.

## Layers

The intended direction of dependencies: a layer includes only the layers above it in this table.

| Layer | Directories                                                                        |
| ----- | ---------------------------------------------------------------------------------- |
| 0     | `core`                                                                             |
| 1     | `config`                                                                           |
| 2     | `scene` (rendering helpers and panels; panels never decide input policy)           |
| 3     | `layout`                                                                           |
| 4     | `view`, `layer`, `lock`, `xwayland`                                                |
| 5     | `workspace`, `overview`                                                            |
| 6     | `output`, `input`                                                                  |
| 7     | `server` (composition and wiring)                                                  |
| top   | `src/main.cpp`, `cli`                                                              |

The tree does not meet this ordering yet: [`dependency-baseline.txt`](../../.github/workflows/scripts/dependency-baseline.txt) lists every existing violation, and the list may only shrink.

## Ownership rules

- The owner decides; callers report. An input handler reports that a press happened at a position, and the owner of an overlay panel decides whether the panel is dismissed and whether it consumes the press.
- `Server` composes and wires components. It does not hold their policy. A feature that needs state from several components gets a component of its own, owned by `Server`, instead of new `Server` methods.
- Do not add a raw accessor to `Server` so a caller can reach a component's internals. Add a method on the owning component that does the job.
- When the right owner does not exist, create it. Putting the logic in the file where the event arrives is the pattern this note exists to stop.
- A pattern that exists nearby is not evidence that it is right. Check it against these rules before copying it.

## Dependency ratchet

`.github/workflows/scripts/check-dependencies.py` reads every `#include "<directory>/…"` under `src/` and records two things: which `src/` directories depend on which, and which files outside `src/server/` include `server/server.h`. It compares both against `dependency-baseline.txt` next to it.

Run it with `just check-deps`. After removing a dependency, `just check-deps --update` drops the stale entries from the baseline.

CI fails on a new entry and on a stale one, so the baseline only ever shrinks unless a pull request adds an entry on purpose and explains why.

## Refactor candidates

In order of value:

1. Overlay panels: the configuration banner, cheatsheet, and confirmation dialog live as members of `Server`, which also holds their visibility, dismissal, and relayout policy. Move them, their stacking trees, and that policy into one owner.
2. Permission prompts: the screen cast, input emulation, input capture, and global shortcut approval flows in `src/server/server.cpp` (`requestScreenCastCommand` through `cancelGlobalShortcuts`), plus `confirmDialog` and `Keyboard::handleConfirmationPress` in `src/input/keyboard.cpp`. One owner, so the keyboard reports keys and the owner decides.
3. `src/server/server_events.cpp`: split by protocol domain into the components that own each protocol's state.
4. Scene tree accessors on `Server` (`xdgTree`, `overviewTree`, `fullscreenTree`, `pinnedTree`, `dragTree`, `dragIconTree`, `lockTree`, `imPopupTree`, and similar): one scene stacking owner that hands out trees by role.
5. `src/output/output.cpp` frame policy that queries `Server` state (tearing eligibility, dirty relayouts): move each decision to the owner being queried.
6. The `view`, `workspace`, and `layout` cycles: decide which side owns placement state and remove the reverse includes.
