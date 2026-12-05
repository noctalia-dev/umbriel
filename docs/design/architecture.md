# Architecture and ownership

Each `src/` directory owns one domain (see [Project Layout](../../CONTRIBUTING.md#project-layout)). Each piece of state has exactly one owning class, and the behavior that decides what happens to that state lives in that owner, not in the code where an event happens to arrive.

## Layers

The intended direction of dependencies: a layer includes its own layer and the layers above it in this table.

| Layer | Directories                                                                                   |
| ----- | --------------------------------------------------------------------------------------------- |
| 0     | `core`                                                                                        |
| 1     | `config`                                                                                      |
| 2     | `scene` (rendering helpers and the compositor's overlays; overlays never decide input policy) |
| 3     | `layout`                                                                                      |
| 4     | `layer`, `lock`, `xwayland`                                                                   |
| 5     | `view`, `workspace`, `overview`                                                               |
| 6     | `output`, `input`                                                                             |
| 7     | `server` (composition and wiring)                                                             |
| top   | `src/main.cpp`, `cli`                                                                         |

The tree does not meet this ordering yet: [`dependency-baseline.txt`](../../.github/workflows/scripts/dependency-baseline.txt) lists every existing violation, and the list may only shrink.

## Ownership rules

- The owner decides; callers report. An input handler reports that a press happened, and the owner decides what it means: `Overlays::dismissForPress` (`src/server/overlays.h`) decides whether the configuration banner hides and whether a pointer press is consumed, and `Permissions::handleKeyPress` (`src/server/permissions.h`) decides how a key answers the visible approval prompt. The cursor and keyboard only act on the answer.
- `Server` composes and wires components. It does not hold their policy. A feature that needs state from several components gets a component of its own, owned by `Server`, instead of new `Server` methods.
- Do not add a raw accessor to `Server` so a caller can reach a component's internals. Add a method on the owning component that does the job.
- When the right owner does not exist, create it. Putting the logic in the file where the event arrives is the pattern this note exists to stop.
- A pattern that exists nearby is not evidence that it is right. Check it against these rules before copying it.
- A view reads its workspace's state (its group and output, scene layer, layout mode, whether it is active), but placement changes go through `Workspace`: layout membership, column extent and full width, and when to arrange (`Workspace::releaseTile`, `presentTileChange`, `setColumnExtent`). A change to the view's own facts that the arrangement reads, such as its title bar height, is reported through `View::placementFactsChanged`.

## Dependency ratchet

`.github/workflows/scripts/check-dependencies.py` reads every `#include "<directory>/…"` under `src/` and records two things: which `src/` directories depend on which, and which files outside `src/server/` include `server/server.h`. It compares both against `dependency-baseline.txt` next to it.

Run it with `just check-deps`. After removing a dependency, `just check-deps --update` drops the stale entries from the baseline.

CI fails on a new entry and on a stale one, so the baseline only ever shrinks unless a pull request adds an entry on purpose and explains why.
