#include "config/action_args.h"

#include "config/layout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  const ActionFlagSpec* findActionFlag(std::string_view word) {
    const auto* flag = std::ranges::find(kActionFlags, word, &ActionFlagSpec::word);
    return flag == kActionFlags.end() ? nullptr : flag;
  }

  ActionArgSpec actionArgSpec(ActionArgKind kind) {
    switch (kind) {
    case ActionArgKind::None:
      return {};
    case ActionArgKind::Screenshot:
      return {.usage = "[<options>]"};
    case ActionArgKind::ScreenshotOutput:
      return {.usage = "[<output>] [<options>]", .fields = {"output"}, .maxWords = 1};
    case ActionArgKind::Command:
      return {.usage = "<cmd...>", .fields = {"command"}, .minWords = 1, .maxWords = std::nullopt};
    case ActionArgKind::Submap:
      return {.usage = "<name>", .fields = {"submap"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::Fraction:
      return {.usage = "<fraction>", .fields = {"fraction"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::Workspace:
      return {
          .usage = "<name> | --index <1-64> [--output <output>]",
          .fields = {"workspace"},
          .maxWords = 1,
          .flags = kActionFlagOutput | kActionFlagIndex
      };
    case ActionArgKind::WorkspaceSwitch:
      return {
          .usage = "<name> [--create] [--pull] | --index <1-64> [--output <output>]",
          .fields = {"workspace"},
          .maxWords = 1,
          .flags = kActionFlagOutput | kActionFlagIndex | kActionFlagCreate | kActionFlagPull
      };
    case ActionArgKind::WorkspaceDestination:
      return {
          .usage = "<name> [--create] | --index <1-64> [--output <output>]",
          .fields = {"workspace"},
          .maxWords = 1,
          .flags = kActionFlagOutput | kActionFlagIndex | kActionFlagCreate
      };
    case ActionArgKind::WorkspaceMoveToOutput:
      return {
          .usage = "<destination> [<name> | --index <1-64> [--output <output>]]",
          .fields = {"destination", "workspace"},
          .minWords = 1,
          .maxWords = 2,
          .flags = kActionFlagOutput | kActionFlagIndex
      };
    case ActionArgKind::WorkspaceReturnHome:
      return {
          .usage = "[<name> | --index <1-64> [--output <output>] | --all]",
          .fields = {"workspace"},
          .maxWords = 1,
          .flags = kActionFlagOutput | kActionFlagIndex | kActionFlagAll
      };
    case ActionArgKind::Output:
      return {.usage = "<output>", .fields = {"output"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::OptionalOutput:
      return {.usage = "[<output>]", .fields = {"output"}, .maxWords = 1};
    case ActionArgKind::OptionalScratchpad:
      return {.usage = "[<scratchpad>]", .fields = {"scratchpad"}, .maxWords = 1};
    case ActionArgKind::WindowId:
      return {.usage = "<window-id>", .fields = {"window"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::OptionalWindowId:
      return {.usage = "[<window-id>]", .fields = {"window"}, .maxWords = 1};
    case ActionArgKind::FractionDelta:
      return {.usage = "<delta>", .fields = {"delta"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::LayoutMode:
      return {
          .usage = "<scrolling|dwindle|master|stacking|toggle [mode1 mode2 ...]>",
          .fields = {"layout", "cycle"},
          .minWords = 1,
          .maxWords = std::nullopt
      };
    case ActionArgKind::ArrangeLayout:
      return {.usage = "<scrolling|dwindle|master>", .fields = {"layout"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::WindowRegion:
      return {
          .usage = "<left|right|top|bottom|top_left|top_right|bottom_left|bottom_right>",
          .fields = {"region"},
          .minWords = 1,
          .maxWords = 1
      };
    case ActionArgKind::ColumnDisplay:
      return {.usage = "<normal|tabbed>", .fields = {"display"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::Index:
      return {.usage = "<index>", .fields = {"index"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::SkipConfirmation:
      return {.usage = "[skip-confirmation]", .fields = {"skip_confirmation"}, .maxWords = 1};
    case ActionArgKind::OverviewMode:
      return {.usage = "[spread]", .fields = {"mode"}, .maxWords = 1};
    case ActionArgKind::WindowSwitcher:
      return {.usage = "[all|output|workspace|current] [reverse]", .fields = {"scope", "reverse"}, .maxWords = 2};
    case ActionArgKind::WindowEffectSet:
      return {
          .usage = "<name> [--window <window-id>]",
          .fields = {"effect"},
          .minWords = 1,
          .maxWords = 1,
          .flags = kActionFlagWindow
      };
    case ActionArgKind::WindowEffectCycle:
      return {
          .usage = "[<pool>] [--window <window-id>]", .fields = {"pool"}, .maxWords = 1, .flags = kActionFlagWindow
      };
    case ActionArgKind::ScreenEffectSet:
      return {
          .usage = "<name> [--output <output>]",
          .fields = {"effect"},
          .minWords = 1,
          .maxWords = 1,
          .flags = kActionFlagOutput
      };
    case ActionArgKind::ScreenEffectCycle:
      return {.usage = "[<pool>] [--output <output>]", .fields = {"pool"}, .maxWords = 1, .flags = kActionFlagOutput};
    case ActionArgKind::CursorEffectSet:
      return {.usage = "<name>", .fields = {"effect"}, .minWords = 1, .maxWords = 1};
    case ActionArgKind::CursorEffectCycle:
      return {.usage = "[<pool>]", .fields = {"pool"}, .maxWords = 1};
    case ActionArgKind::SdrWhite:
      return {
          .usage = "<nits> [--output <output>]",
          .fields = {"nits"},
          .minWords = 1,
          .maxWords = 1,
          .flags = kActionFlagOutput
      };
    case ActionArgKind::WindowMoveTo:
      return {
          .usage = "<anchor> <x> <y> [--window <window-id>]",
          .fields = {"anchor", "x", "y"},
          .minWords = 3,
          .maxWords = 3,
          .flags = kActionFlagWindow
      };
    case ActionArgKind::WindowMoveBy:
      return {
          .usage = "<delta-x> <delta-y> [--window <window-id>]",
          .fields = {"dx", "dy"},
          .minWords = 2,
          .maxWords = 2,
          .flags = kActionFlagWindow
      };
    case ActionArgKind::WindowOpacitySet:
      return {
          .usage = "<opacity|reset> [--window <window-id>]",
          .fields = {"opacity", "reset"},
          .minWords = 1,
          .maxWords = 1,
          .flags = kActionFlagWindow
      };
    case ActionArgKind::WindowOpacityModify:
      return {
          .usage = "<delta> [--window <window-id>]",
          .fields = {"delta"},
          .minWords = 1,
          .maxWords = 1,
          .flags = kActionFlagWindow
      };
    case ActionArgKind::WindowMoveSplit:
      return {.usage = "<dx> <dy>", .fields = {"dx", "dy"}, .minWords = 2, .maxWords = 2};
    case ActionArgKind::DwellClickMode:
      return {.usage = "<left|right|middle|double|drag>", .fields = {"mode"}, .minWords = 1, .maxWords = 1};
    }
    std::unreachable();
  }

  bool validActionFraction(double fraction) {
    return std::isfinite(fraction) && fraction >= 0.1 && fraction <= kMaxWideFraction;
  }

  bool validActionFractionDelta(double delta) { return delta != 0.0 && validActionSplitTravel(delta); }

  bool validActionSplitTravel(double travel) { return std::isfinite(travel) && std::fabs(travel) <= 0.9; }

  bool validActionOpacity(double opacity) { return std::isfinite(opacity) && opacity >= 0.0 && opacity <= 1.0; }

  bool validActionOpacityDelta(double delta) { return std::isfinite(delta) && delta != 0.0 && std::fabs(delta) <= 1.0; }

  bool validSdrWhiteNits(double nits) { return std::isfinite(nits) && nits >= 80.0 && nits <= 1000.0; }

} // namespace umbriel
