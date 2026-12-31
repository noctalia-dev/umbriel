#pragma once

#include "config/input.h"
#include "config/layout.h"
#include "config/screenshot_options.h"
#include "config/window_position.h"
#include "config/window_region.h"
#include "config/workspaces.h"

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace umbriel {

  // What an action acts with. Exactly one payload is valid for a given action, so they live in a variant.
  struct SpawnArg {
    std::string command;
    bool operator==(const SpawnArg&) const = default;
  };
  struct SubmapArg {
    std::string name;
    bool operator==(const SubmapArg&) const = default;
  };

  inline bool validSubmapName(std::string_view name) {
    return !name.empty() && name != "disable" && !name.contains(']');
  }

  // Pops the current submap instead of pushing a new one. Recognised in both the action and matcher so a
  // default-context bind can be an emergency exit.
  inline constexpr std::string_view kSubmapResetWord = "reset";
  inline bool isSubmapReset(const SubmapArg& arg) { return arg.name == kSubmapResetWord; }

  struct FractionArg {
    double fraction = 0.0;
    bool operator==(const FractionArg&) const = default;
  };
  struct WorkspaceArg {
    WorkspaceReference reference;
    std::string output; // only valid with WorkspaceIndex; empty = cursor-preferred output
    bool create = false;
    bool pull = false;
    bool operator==(const WorkspaceArg&) const = default;
  };
  struct OutputArg {
    std::string output; // empty = the focused output
    bool operator==(const OutputArg&) const = default;
  };
  struct WorkspaceMoveToOutputArg {
    std::string destination;
    std::optional<WorkspaceArg> workspace; // absent = the active workspace
    bool operator==(const WorkspaceMoveToOutputArg&) const = default;
  };
  struct WorkspaceReturnHomeArg {
    std::optional<WorkspaceArg> workspace; // absent = active workspace unless `all` is set
    bool all = false;
    bool operator==(const WorkspaceReturnHomeArg&) const = default;
  };
  struct ScratchpadArg {
    std::string name; // empty = the implicit default scratchpad
    bool operator==(const ScratchpadArg&) const = default;
  };
  struct WindowIdArg {
    std::string id; // empty = the focused window
    bool operator==(const WindowIdArg&) const = default;
  };
  struct LayoutModeArg {
    std::optional<LayoutMode> mode; // nullopt toggles through toggleSequence
    std::vector<LayoutMode>
        toggleSequence; // distinct modes in toggle order; empty = scrolling, dwindle, master, stacking
    bool operator==(const LayoutModeArg&) const = default;
  };
  // A one-shot arrangement template. Unlike LayoutModeArg, this cannot toggle
  // or select stacking: it only describes geometry for a temporary layout.
  struct ArrangeLayoutArg {
    LayoutMode mode = LayoutMode::Master;
    bool operator==(const ArrangeLayoutArg&) const = default;
  };
  struct WindowRegionArg {
    WindowRegion region = WindowRegion::Left;
    bool operator==(const WindowRegionArg&) const = default;
  };
  struct ColumnDisplayArg {
    ColumnDisplay display = ColumnDisplay::Normal;
    bool operator==(const ColumnDisplayArg&) const = default;
  };
  struct IndexArg {
    int index = 1; // counted from 1, or from the end when negative
    bool operator==(const IndexArg&) const = default;
  };
  struct QuitArg {
    bool skipConfirmation = false;
    bool operator==(const QuitArg&) const = default;
  };
  struct WindowSwitcherArg {
    std::string scope;
    bool reverse = false;
    bool operator==(const WindowSwitcherArg&) const = default;
  };

  struct OverviewModeArg {
    bool spread = false; // the window spread instead of the workspace overview
    bool operator==(const OverviewModeArg&) const = default;
  };
  struct SdrWhiteArg {
    // SDR reference white in cd/m², in the same range the config's `sdr_white` accepts.
    double nits = 0.0;
    std::string output; // empty = the preferred output
    bool operator==(const SdrWhiteArg&) const = default;
  };

  struct EffectWindowArg {
    std::string name; // empty = cycle the underlying pool
    std::string id;   // empty = the focused owner
    bool operator==(const EffectWindowArg&) const = default;
  };
  struct EffectScreenArg {
    std::string name;   // empty = cycle the underlying pool
    std::string output; // empty = the preferred output
    bool operator==(const EffectScreenArg&) const = default;
  };
  struct EffectCursorArg {
    std::string name; // empty = cycle the underlying pool
    bool operator==(const EffectCursorArg&) const = default;
  };
  struct WindowMoveToArg {
    std::string id; // empty = the focused window
    WindowPosition position;
    bool operator==(const WindowMoveToArg&) const = default;
  };
  struct WindowMoveByArg {
    std::string id; // empty = the focused window
    int deltaX = 0;
    int deltaY = 0;
    bool operator==(const WindowMoveByArg&) const = default;
  };
  struct WindowMoveSplitArg {
    double deltaX = 0.0; // fractions of the usable tiled area; 0 skips the axis
    double deltaY = 0.0;
    bool operator==(const WindowMoveSplitArg&) const = default;
  };
  struct WindowOpacitySetArg {
    std::string id;                // empty = the focused window
    std::optional<double> opacity; // nullopt = reset
    bool operator==(const WindowOpacitySetArg&) const = default;
  };
  struct WindowOpacityModifyArg {
    std::string id; // empty = the focused window
    double delta = 0.0;
    bool operator==(const WindowOpacityModifyArg&) const = default;
  };
  struct DwellClickModeArg {
    DwellClickMode mode = DwellClickMode::Left;
    bool operator==(const DwellClickModeArg&) const = default;
  };

  using KeybindPayload = std::variant<
      std::monostate, SpawnArg, ScreenshotArg, SubmapArg, FractionArg, WorkspaceArg, OutputArg, ScratchpadArg,
      WindowIdArg, LayoutModeArg, ArrangeLayoutArg, ColumnDisplayArg, IndexArg, QuitArg, OverviewModeArg,
      WindowSwitcherArg, EffectWindowArg, EffectScreenArg, EffectCursorArg, SdrWhiteArg, WindowMoveToArg,
      WindowMoveByArg, WindowOpacitySetArg, WindowOpacityModifyArg, WindowRegionArg, WorkspaceMoveToOutputArg,
      WorkspaceReturnHomeArg, WindowMoveSplitArg, DwellClickModeArg>;

} // namespace umbriel
