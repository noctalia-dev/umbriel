#include "scene/cheatsheet_rows.h"

#include "config/window_position.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath>
#include <xkbcommon/xkbcommon.h>
extern "C" {
#include <wlr/types/wlr_keyboard.h>
}
// clang-format on

#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <string_view>

namespace {

  using umbriel::CheatsheetRow;
  using umbriel::Group;

  const char* wheelName(umbriel::WheelDirection dir) {
    switch (dir) {
    case umbriel::WheelDirection::Up:
      return "WheelUp";
    case umbriel::WheelDirection::Down:
      return "WheelDown";
    case umbriel::WheelDirection::Left:
      return "WheelLeft";
    case umbriel::WheelDirection::Right:
      return "WheelRight";
    default:
      return nullptr;
    }
  }

  std::string prettifyKeysym(const char* raw) {
    // Single lowercase ASCII letter -> uppercase.
    if (raw[0] != '\0' && raw[1] == '\0' && raw[0] >= 'a' && raw[0] <= 'z') {
      return std::string(1, static_cast<char>(raw[0] - 'a' + 'A'));
    }

    struct Alias {
      const char* from;
      const char* to;
    };
    static constexpr Alias kAliases[] = {
        {"Left", "\xe2\x86\x90"},  // ←
        {"Right", "\xe2\x86\x92"}, // →
        {"Up", "\xe2\x86\x91"},    // ↑
        {"Down", "\xe2\x86\x93"},  // ↓
        {"comma", ","},
        {"period", "."},
        {"slash", "/"},
        {"minus", "-"},
        {"equal", "="},
        {"semicolon", ";"},
        {"apostrophe", "'"},
        {"grave", "`"},
        {"bracketleft", "["},
        {"bracketright", "]"},
        {"backslash", "\\"},
        {"space", "Space"},
        {"Prior", "PgUp"},
        {"Next", "PgDn"},
    };
    for (const auto& alias : kAliases) {
      if (std::string_view(raw) == alias.from) {
        return alias.to;
      }
    }
    return raw;
  }

  std::string buildChordLabel(const umbriel::Keybind& bind) {
    std::string result;
    auto appendMod = [&](const char* name) {
      if (!result.empty()) {
        result += '+';
      }
      result += name;
    };
    if (bind.useMod) {
      appendMod("Mod");
    }
    if ((bind.modifiers & WLR_MODIFIER_LOGO) != 0) {
      appendMod("Super");
    }
    if ((bind.modifiers & WLR_MODIFIER_CTRL) != 0) {
      appendMod("Ctrl");
    }
    if ((bind.modifiers & WLR_MODIFIER_ALT) != 0) {
      appendMod("Alt");
    }
    if ((bind.modifiers & WLR_MODIFIER_SHIFT) != 0) {
      appendMod("Shift");
    }
    if (bind.modifierOnly) {
      return result;
    }

    if (!result.empty()) {
      result += '+';
    }
    if (bind.wheel != umbriel::WheelDirection::None) {
      const char* name = wheelName(bind.wheel);
      result += name != nullptr ? name : "Wheel?";
    } else if (bind.mouseButton != 0) {
      const char* name = umbriel::mouseButtonName(bind.mouseButton);
      result += name != nullptr ? name : "Mouse?";
    } else {
      char buf[64];
      xkb_keysym_get_name(bind.keysym, buf, sizeof(buf));
      result += prettifyKeysym(buf);
    }
    if (bind.onRelease) {
      result += " (release)";
    }
    return result;
  }

  // Decompose a spawn command into a basename and arguments for compact display.
  // IPC pattern "<binary> msg <args>" collapses the "msg" boilerplate.
  struct SpawnParts {
    std::string binary; // basename of the executable
    std::string args;   // arguments (empty for single-word commands)
  };

  SpawnParts splitSpawnCommand(const std::string& cmd) {
    if (cmd.empty()) {
      return {"", ""};
    }
    std::string_view view(cmd);
    const size_t firstSpace = view.find(' ');
    std::string_view binPath = view.substr(0, firstSpace);
    const size_t slash = binPath.rfind('/');
    std::string base(slash != std::string_view::npos ? binPath.substr(slash + 1) : binPath);
    if (firstSpace == std::string_view::npos) {
      return {std::move(base), ""};
    }
    std::string_view rest = view.substr(firstSpace + 1);
    // Collapse "<binary> msg <args>" -> args only.
    if (rest.starts_with("msg ") && rest.size() > 4) {
      return {std::move(base), std::string(rest.substr(4))};
    }
    return {std::move(base), std::string(rest)};
  }

  std::string workspaceReferenceLabel(const umbriel::WorkspaceReference& reference) {
    if (const auto* index = std::get_if<umbriel::WorkspaceIndex>(&reference)) {
      return std::to_string(index->value);
    }
    const auto* name = std::get_if<umbriel::WorkspaceName>(&reference);
    if (name == nullptr) {
      return {};
    }
    const bool digitsOnly = !name->value.empty()
        && std::ranges::all_of(name->value, [](char value) { return value >= '0' && value <= '9'; });
    return digitsOnly ? "--name " + name->value : name->value;
  }

  // Appends a ` --<flag> <value>` qualifier, without a leading space when `value` is still empty.
  void appendFlag(std::string& value, std::string_view flag, const std::string& flagValue) {
    if (flagValue.empty()) {
      return;
    }
    if (!value.empty()) {
      value += ' ';
    }
    value += std::format("--{} {}", flag, flagValue);
  }

  // Empty unless the bind targets a workspace. Used to collapse the runs of
  // per-digit positional workspace binds into a single row.
  std::string workspaceSelectorName(const umbriel::Keybind& bind) {
    const auto* workspace = umbriel::payloadIf<umbriel::WorkspaceArg>(bind);
    return workspace != nullptr ? workspaceReferenceLabel(workspace->reference) : std::string{};
  }

  // Driven by the spec's argument kind and the bind's payload variant, so the
  // set of parameterized actions lives in exactly one place: the spec table.
  std::string actionLabel(const umbriel::Keybind& bind) {
    for (const auto& spec : umbriel::actionSpecs()) {
      if (spec.action != bind.action) {
        continue;
      }
      std::string name(spec.name);
      switch (spec.argKind) {
      case umbriel::ActionArgKind::None:
        return name;
      case umbriel::ActionArgKind::Screenshot:
      case umbriel::ActionArgKind::ScreenshotOutput:
        if (const auto* arg = umbriel::payloadIf<umbriel::ScreenshotArg>(bind)) {
          if (!arg->output.empty()) {
            name += " " + arg->output;
          }
          if (!arg->pipe.empty()) {
            name += " --pipe '" + arg->pipe + "'";
          }
        }
        return name;
      case umbriel::ActionArgKind::Command:
        if (const auto* spawn = umbriel::payloadIf<umbriel::SpawnArg>(bind)) {
          return name + " " + spawn->command;
        }
        return name;
      case umbriel::ActionArgKind::Submap:
        if (const auto* submap = umbriel::payloadIf<umbriel::SubmapArg>(bind)) {
          return name + " " + (submap->name.empty() ? "unnamed" : submap->name);
        }
        return name;
      case umbriel::ActionArgKind::Fraction:
        if (const auto* fraction = umbriel::payloadIf<umbriel::FractionArg>(bind)) {
          return std::format("{} {:.2g}", name, fraction->fraction);
        }
        return name;
      case umbriel::ActionArgKind::FractionDelta:
        if (const auto* fraction = umbriel::payloadIf<umbriel::FractionArg>(bind)) {
          return std::format("{} {:+.2g}", name, fraction->fraction);
        }
        return name;
      case umbriel::ActionArgKind::LayoutMode:
        if (const auto* arg = umbriel::payloadIf<umbriel::LayoutModeArg>(bind)) {
          if (arg->mode.has_value()) {
            return name + " " + std::string(umbriel::layoutModeName(*arg->mode));
          }
          std::string label = name + " toggle";
          for (const auto mode : arg->toggleSequence) {
            label += ' ';
            label += umbriel::layoutModeName(mode);
          }
          return label;
        }
        return name;
      case umbriel::ActionArgKind::ArrangeLayout:
        if (const auto* arg = umbriel::payloadIf<umbriel::ArrangeLayoutArg>(bind)) {
          return name + " " + std::string(umbriel::layoutModeName(arg->mode));
        }
        return name;
      case umbriel::ActionArgKind::WindowRegion:
        if (const auto* arg = umbriel::payloadIf<umbriel::WindowRegionArg>(bind)) {
          return name + " " + std::string(umbriel::windowRegionName(arg->region));
        }
        return name;
      case umbriel::ActionArgKind::ColumnDisplay:
        if (const auto* arg = umbriel::payloadIf<umbriel::ColumnDisplayArg>(bind)) {
          return name + (arg->display == umbriel::ColumnDisplay::Tabbed ? " tabbed" : " normal");
        }
        return name;
      case umbriel::ActionArgKind::Index:
        if (const auto* arg = umbriel::payloadIf<umbriel::IndexArg>(bind)) {
          return std::format("{} {}", name, arg->index);
        }
        return name;
      case umbriel::ActionArgKind::WorkspaceMoveToOutput:
        if (const auto* arg = umbriel::payloadIf<umbriel::WorkspaceMoveToOutputArg>(bind)) {
          std::string label = name + " " + arg->destination;
          if (arg->workspace) {
            label += " " + workspaceReferenceLabel(arg->workspace->reference);
            appendFlag(label, "output", arg->workspace->output);
          }
          return label;
        }
        return name;
      case umbriel::ActionArgKind::Workspace:
      case umbriel::ActionArgKind::WorkspaceSwitch:
      case umbriel::ActionArgKind::WorkspaceDestination:
        if (const auto* workspace = umbriel::payloadIf<umbriel::WorkspaceArg>(bind)) {
          std::string label = name + " " + workspaceReferenceLabel(workspace->reference);
          if (!workspace->output.empty()) {
            label += " --output " + workspace->output;
          }
          if (workspace->create) {
            label += " --create";
          }
          if (workspace->pull) {
            label += " --pull";
          }
          return label;
        }
        return name;
      case umbriel::ActionArgKind::WorkspaceReturnHome:
        if (const auto* arg = umbriel::payloadIf<umbriel::WorkspaceReturnHomeArg>(bind)) {
          if (arg->all) {
            return name + " --all";
          }
          if (arg->workspace) {
            std::string label = name + " " + workspaceReferenceLabel(arg->workspace->reference);
            appendFlag(label, "output", arg->workspace->output);
            return label;
          }
        }
        return name;
      case umbriel::ActionArgKind::WindowEffectSet:
      case umbriel::ActionArgKind::WindowEffectCycle:
        if (const auto* arg = umbriel::payloadIf<umbriel::EffectWindowArg>(bind)) {
          std::string value = arg->name;
          appendFlag(value, "window", arg->id);
          return value.empty() ? name : std::format("{} {}", name, value);
        }
        return name;
      case umbriel::ActionArgKind::ScreenEffectSet:
      case umbriel::ActionArgKind::ScreenEffectCycle:
        if (const auto* arg = umbriel::payloadIf<umbriel::EffectScreenArg>(bind)) {
          std::string value = arg->name;
          appendFlag(value, "output", arg->output);
          return value.empty() ? name : std::format("{} {}", name, value);
        }
        return name;
      case umbriel::ActionArgKind::CursorEffectSet:
      case umbriel::ActionArgKind::CursorEffectCycle:
        if (const auto* arg = umbriel::payloadIf<umbriel::EffectCursorArg>(bind)) {
          std::string value = arg->name;
          return value.empty() ? name : std::format("{} {}", name, value);
        }
        return name;
      case umbriel::ActionArgKind::Output:
      case umbriel::ActionArgKind::OptionalOutput:
        if (const auto* output = umbriel::payloadIf<umbriel::OutputArg>(bind);
            output != nullptr && !output->output.empty()) {
          return name + " " + output->output;
        }
        return name;
      case umbriel::ActionArgKind::OptionalScratchpad:
        if (const auto* scratchpad = umbriel::payloadIf<umbriel::ScratchpadArg>(bind);
            scratchpad != nullptr && !scratchpad->name.empty()) {
          return name + " " + scratchpad->name;
        }
        return name;
      case umbriel::ActionArgKind::WindowId:
      case umbriel::ActionArgKind::OptionalWindowId:
        if (const auto* window = umbriel::payloadIf<umbriel::WindowIdArg>(bind);
            window != nullptr && !window->id.empty()) {
          return name + " " + window->id;
        }
        return name;
      case umbriel::ActionArgKind::SkipConfirmation:
        if (const auto* quit = umbriel::payloadIf<umbriel::QuitArg>(bind); quit != nullptr && quit->skipConfirmation) {
          return name + " skip-confirmation";
        }
        return name;
      case umbriel::ActionArgKind::WindowSwitcher:
        if (const auto* arg = umbriel::payloadIf<umbriel::WindowSwitcherArg>(bind)) {
          return name + (arg->scope.empty() ? "" : " " + arg->scope) + (arg->reverse ? " reverse" : "");
        }
        return name;
      case umbriel::ActionArgKind::OverviewMode:
        if (const auto* mode = umbriel::payloadIf<umbriel::OverviewModeArg>(bind); mode != nullptr && mode->spread) {
          return name + " spread";
        }
        return name;
      case umbriel::ActionArgKind::SdrWhite:
        if (const auto* arg = umbriel::payloadIf<umbriel::SdrWhiteArg>(bind)) {
          std::string value = std::format("{:g}", arg->nits);
          appendFlag(value, "output", arg->output);
          return std::format("{} {}", name, value);
        }
        return name;
      case umbriel::ActionArgKind::WindowMoveTo:
        if (const auto* moveTo = umbriel::payloadIf<umbriel::WindowMoveToArg>(bind); moveTo != nullptr) {
          std::string val(umbriel::windowPositionAnchorName(moveTo->position.anchor));
          val += " " + std::to_string(moveTo->position.x);
          val += " " + std::to_string(moveTo->position.y);
          appendFlag(val, "window", moveTo->id);
          return std::format("{} {}", name, val);
        }
        return name;
      case umbriel::ActionArgKind::WindowMoveBy:
        if (const auto* moveBy = umbriel::payloadIf<umbriel::WindowMoveByArg>(bind); moveBy != nullptr) {
          std::string val = std::to_string(moveBy->deltaX);
          val += " " + std::to_string(moveBy->deltaY);
          appendFlag(val, "window", moveBy->id);
          return std::format("{} {}", name, val);
        }
        return name;
      case umbriel::ActionArgKind::WindowOpacitySet:
        if (const auto* arg = umbriel::payloadIf<umbriel::WindowOpacitySetArg>(bind); arg != nullptr) {
          std::string val =
              arg->opacity.has_value() ? std::format("{:g}", *arg->opacity) : std::string(umbriel::kOpacityResetWord);
          appendFlag(val, "window", arg->id);
          return std::format("{} {}", name, val);
        }
        return name;
      case umbriel::ActionArgKind::WindowOpacityModify:
        if (const auto* arg = umbriel::payloadIf<umbriel::WindowOpacityModifyArg>(bind); arg != nullptr) {
          std::string val = std::format("{:+g}", arg->delta);
          appendFlag(val, "window", arg->id);
          return std::format("{} {}", name, val);
        }
        return name;
      }
      return name;
    }
    return "unknown";
  }

  // Row data
  const char* groupTitleImpl(Group group) {
    switch (group) {
    case Group::Apps:
      return "Apps";
    case Group::Screencasting:
      return "Screencasting";
    case Group::Screenshots:
      return "Screenshots";
    case Group::Focus:
      return "Focus";
    case Group::MoveSize:
      return "Move & size";
    case Group::Windows:
      return "Windows";
    case Group::Scratchpad:
      return "Scratchpad";
    case Group::Workspaces:
      return "Workspaces";
    case Group::Overview:
      return "Overview";
    case Group::System:
      return "System";
    default:
      return nullptr; // submaps handled separately
    }
  }

  Group groupForActionImpl(umbriel::KeybindAction action) {
    using A = umbriel::KeybindAction;
    switch (action) {
    case A::Spawn:
    case A::SpawnFloating:
      return Group::Apps;
    case A::ScreenCastClear:
    case A::ScreenCastSetOutput:
    case A::ScreenCastSetWindow:
    case A::ScreenCastFollowWindow:
    case A::ScreenCastFollowOutput:
    case A::ScreenCastFollowStop:
      return Group::Screencasting;
    case A::ScreenshotOutput:
    case A::ScreenshotAll:
    case A::ScreenshotRegion:
    case A::ScreenshotWindow:
      return Group::Screenshots;
    case A::WindowFocusLeft:
    case A::WindowFocusRight:
    case A::WindowFocusOrOutputLeft:
    case A::WindowFocusOrOutputRight:
    case A::ColumnFocusFirst:
    case A::ColumnFocusLast:
    case A::ColumnFocusTab:
    case A::ColumnFocusTabNext:
    case A::ColumnFocusTabPrevious:
    case A::WindowFocusUp:
    case A::WindowFocusDown:
    case A::WindowFocusOrWorkspaceUp:
    case A::WindowFocusOrWorkspaceDown:
    case A::WindowFocusOrOutputUp:
    case A::WindowFocusOrOutputDown:
    case A::WindowFocusNext:
    case A::WindowFocusPrevious:
    case A::WindowFocusId:
    case A::WindowFocusWarpId:
    case A::WindowFocusSwitchFloating:
    case A::WindowFocusLast:
    case A::WorkspaceFocusLast:
      return Group::Focus;
    case A::ColumnMoveLeft:
    case A::ColumnMoveRight:
    case A::WindowMoveOrOutputLeft:
    case A::WindowMoveOrOutputRight:
    case A::ColumnMoveToFirst:
    case A::ColumnMoveToLast:
    case A::ColumnCenter:
    case A::WindowMoveUp:
    case A::WindowMoveDown:
    case A::WindowMoveLeft:
    case A::WindowMoveRight:
    case A::WindowMoveOrWorkspaceUp:
    case A::WindowMoveOrWorkspaceDown:
    case A::WindowMoveOrOutputUp:
    case A::WindowMoveOrOutputDown:
    case A::WindowConsumeFromLeft:
    case A::WindowConsumeFromRight:
    case A::WindowConsumeLeft:
    case A::WindowConsumeOrExpelLeft:
    case A::WindowConsumeRight:
    case A::WindowConsumeOrExpelRight:
    case A::WindowCyclePrimaryExtent:
    case A::WindowCyclePrimaryExtentBack:
    case A::WindowSetPrimaryExtent:
    case A::WindowModifyPrimaryExtent:
    case A::WindowModifyWidthLeft:
    case A::WindowModifyWidthRight:
    case A::WindowSetSecondaryExtent:
    case A::WindowModifySecondaryExtent:
    case A::WindowModifyHeightUp:
    case A::WindowModifyHeightDown:
    case A::WindowCycleSecondaryExtent:
    case A::WindowCycleSecondaryExtentBack:
    case A::WindowSetRegion:
    case A::WindowClearRegion:
    case A::WindowCenter:
    case A::WindowMoveTo:
    case A::WindowMoveBy:
    case A::LayoutScrollLeft:
    case A::LayoutScrollRight:
    case A::LayoutScrollUp:
    case A::LayoutScrollDown:
    case A::LayoutScrollDrag:
    case A::WindowMoveToOutputLeft:
    case A::WindowMoveToOutputRight:
    case A::WindowMoveToOutputUp:
    case A::WindowMoveToOutputDown:
    case A::WindowMoveToOutputNext:
    case A::WindowMoveToOutputPrevious:
    case A::ColumnMoveToOutputLeft:
    case A::ColumnMoveToOutputRight:
    case A::ColumnMoveToOutputUp:
    case A::ColumnMoveToOutputDown:
    case A::WindowSwapNext:
    case A::WindowSwapPrevious:
    case A::WindowSwapLeft:
    case A::WindowSwapRight:
    case A::WindowSwapUp:
    case A::WindowSwapDown:
    case A::LayoutMasterCountIncrease:
    case A::LayoutMasterCountDecrease:
    case A::LayoutToggleSplit:
      return Group::MoveSize;
    case A::WindowClose:
    case A::WindowKill:
    case A::WindowMinimize:
    case A::WindowRestoreMinimized:
    case A::WindowSetOpacity:
    case A::WindowModifyOpacity:
    case A::ToggleFloating:
    case A::ToggleMaximize:
    case A::ToggleMaximizeToEdges:
    case A::ToggleFullscreen:
    case A::ToggleWindowedFullscreen:
    case A::TogglePinned:
    case A::ColumnToggleTabbed:
    case A::ColumnSetDisplay:
    case A::ColumnMoveTabNext:
    case A::ColumnMoveTabPrevious:
    case A::ColumnToggleTabBar:
    case A::ColumnShowTabBar:
    case A::ColumnHideTabBar:
      return Group::Windows;
    case A::WindowMoveToScratchpad:
    case A::WindowRestoreFromScratchpad:
    case A::WindowToggleScratchpad:
    case A::ScratchpadToggle:
    case A::ScratchpadFocusNext:
    case A::ScratchpadWindowShowNext:
    case A::ScratchpadWindowShowPrevious:
    case A::ScratchpadWindowCycle:
    case A::ScratchpadWindowCyclePrevious:
      return Group::Scratchpad;
    case A::WorkspaceSwitch:
    case A::WorkspaceToggleShowDesktop:
    case A::ColumnMoveToWorkspace:
    case A::ColumnMoveToWorkspaceNext:
    case A::ColumnMoveToWorkspacePrevious:
    case A::WindowMoveToWorkspace:
    case A::WindowMoveToWorkspaceSilent:
    case A::WindowMoveToWorkspaceSilentNext:
    case A::WindowMoveToWorkspaceSilentPrevious:
    case A::WindowMoveToWorkspaceNext:
    case A::WindowMoveToWorkspacePrevious:
    case A::WorkspaceNext:
    case A::WorkspacePrevious:
    case A::WorkspaceMoveDown:
    case A::WorkspaceMoveUp:
    case A::WorkspaceSetLayout:
    case A::WorkspaceArrange:
    case A::WorkspaceMoveToOutput:
    case A::WorkspaceMoveToOutputLeft:
    case A::WorkspaceMoveToOutputRight:
    case A::WorkspaceMoveToOutputUp:
    case A::WorkspaceMoveToOutputDown:
    case A::WorkspaceMoveToOutputNext:
    case A::WorkspaceMoveToOutputPrevious:
    case A::WorkspaceSwapActiveOutputLeft:
    case A::WorkspaceSwapActiveOutputRight:
    case A::WorkspaceSwapActiveOutputUp:
    case A::WorkspaceSwapActiveOutputDown:
    case A::WorkspaceSwapActiveOutputNext:
    case A::WorkspaceSwapActiveOutputPrevious:
    case A::WorkspaceSwap:
    case A::WorkspaceReturnHome:
      return Group::Workspaces;
    case A::OutputFocusLeft:
    case A::OutputFocusRight:
    case A::OutputFocusUp:
    case A::OutputFocusDown:
    case A::OutputFocusNext:
    case A::OutputFocusPrevious:
      return Group::Focus;
    case A::OverviewToggle:
    case A::OverviewOpen:
    case A::OverviewClose:
    case A::WindowSwitcherOpen:
    case A::WindowSwitcherClose:
    case A::WindowSwitcherCycle:
    case A::WindowSwitcherHold:
      return Group::Overview;
    case A::ConfigReload:
    case A::CursorHide:
    case A::CursorShow:
    case A::ZoomIn:
    case A::ZoomOut:
    case A::ZoomReset:
    case A::DpmsOff:
    case A::DpmsOn:
    case A::OutputDisable:
    case A::OutputEnable:
    case A::OutputToggle:
    case A::OutputSdrWhite:
    case A::SessionLock:
    case A::SessionQuit:
    case A::Submap:
    case A::CheatsheetToggle:
    case A::CheatsheetOpen:
    case A::CheatsheetClose:
    case A::KeyboardLayoutNext:
    case A::KeyboardLayoutSet:
    case A::ShortcutsInhibitToggle:
      return Group::System;
    default:
      return Group::System;
    }
  }

  // Merge key: groups keybinds with identical action for stacked display.
  struct MergeKey {
    std::string submap;
    std::string submapAfter;
    umbriel::KeybindAction action;
    std::string actionLabel;
    uint32_t modifiers;
    bool useMod;
    bool onRelease;

    bool operator<(const MergeKey& other) const {
      if (submap != other.submap) {
        return submap < other.submap;
      }
      if (submapAfter != other.submapAfter) {
        return submapAfter < other.submapAfter;
      }
      if (action != other.action) {
        return action < other.action;
      }
      if (actionLabel != other.actionLabel) {
        return actionLabel < other.actionLabel;
      }
      if (modifiers != other.modifiers) {
        return modifiers < other.modifiers;
      }
      if (useMod != other.useMod) {
        return useMod < other.useMod;
      }
      return onRelease < other.onRelease;
    }
  };

} // namespace

namespace umbriel {

  size_t cheatsheetChordColumns(std::string_view chord) {
    size_t columns = 0;
    for (const char byte : chord) {
      if ((static_cast<unsigned char>(byte) & 0xC0U) != 0x80U) {
        ++columns;
      }
    }
    return columns;
  }

  int columnsNeededFor(std::span<const int> blockSizes, int limit) {
    int columns = 1;
    int used = 0;
    for (const int size : blockSizes) {
      if (used > 0 && used + size > limit) {
        ++columns;
        used = 0;
      }
      used += size;
    }
    return columns;
  }

  int balancedColumnHeight(std::span<const int> blockSizes, int numCols) {
    int low = 0;
    int high = 0;
    for (const int size : blockSizes) {
      low = std::max(low, size);
      high += size;
    }
    const int columns = std::max(1, numCols);
    while (low < high) {
      const int mid = low + (high - low) / 2;
      if (columnsNeededFor(blockSizes, mid) <= columns) {
        high = mid;
      } else {
        low = mid + 1;
      }
    }
    return low;
  }

  const char* groupTitle(Group group) { return groupTitleImpl(group); }

  Group groupForAction(KeybindAction action) { return groupForActionImpl(action); }

  std::span<const Group> fixedGroupOrder() {
    static constexpr Group kFixedGroups[] = {
        Group::Apps,    Group::Screencasting, Group::Screenshots, Group::Focus,    Group::MoveSize,
        Group::Windows, Group::Scratchpad,    Group::Workspaces,  Group::Overview, Group::System,
    };
    return kFixedGroups;
  }

  std::vector<CheatsheetRow> buildCheatsheetRows(std::span<const Keybind> keybinds) {

    // Collect rows, merging keybinds with identical action into one group. Each group becomes multiple display rows:
    // first shows the action, subsequent rows show the chord with a dim ditto mark.
    struct RawRow {
      std::vector<std::string> chords;
      std::string actionStr;
      KeybindAction actionType;
      std::string submap;
      std::string submapAfter;
      // From the first bind in the group (for workspace collapse).
      uint32_t keysym;
      std::string workspaceName;
      uint32_t modifiers;
      bool useMod;
      bool onRelease;
    };

    std::map<MergeKey, size_t> mergeIndex;
    std::vector<RawRow> rawRows;

    for (const auto& bind : keybinds) {
      if (bind.action == KeybindAction::None) {
        continue;
      }

      std::string chord = buildChordLabel(bind);
      std::string aLabel = actionLabel(bind);
      const std::string submapAfter = bind.submapAfter.has_value() ? bind.submapAfter->name : std::string{};

      MergeKey key{
          .submap = bind.submap,
          .submapAfter = submapAfter,
          .action = bind.action,
          .actionLabel = aLabel,
          .modifiers = bind.modifiers,
          .useMod = bind.useMod,
          .onRelease = bind.onRelease,
      };

      auto it = mergeIndex.find(key);
      if (it != mergeIndex.end()) {
        rawRows[it->second].chords.push_back(std::move(chord));
      } else {
        mergeIndex[key] = rawRows.size();
        rawRows.push_back({
            .chords = {std::move(chord)},
            .actionStr = std::move(aLabel),
            .actionType = bind.action,
            .submap = bind.submap,
            .submapAfter = submapAfter,
            .keysym = bind.keysym,
            .workspaceName = workspaceSelectorName(bind),
            .modifiers = bind.modifiers,
            .useMod = bind.useMod,
            .onRelease = bind.onRelease,
        });
      }
    }

    // Expand merged groups into display rows: first chord gets the action,
    // additional chords get a dim ditto mark (\u2033).
    std::vector<CheatsheetRow> rows;
    rows.reserve(keybinds.size());
    for (auto& raw : rawRows) {
      // For spawn actions, decompose into binary + args for sub-grouped display.
      std::string displayAction = raw.actionStr;
      SpawnParts spawn;
      if (raw.actionType == KeybindAction::Spawn || raw.actionType == KeybindAction::SpawnFloating) {
        // actionStr is "<action name> <command>".
        if (const size_t space = displayAction.find(' '); space != std::string::npos) {
          spawn = splitSpawnCommand(displayAction.substr(space + 1));
          if (raw.actionType == KeybindAction::SpawnFloating) {
            spawn.args = spawn.args.empty() ? "(floating)" : spawn.args + " (floating)";
          }
          // Display action is the args (or binary if no args).
          displayAction = spawn.args.empty() ? spawn.binary : spawn.args;
        }
      }
      if (displayAction.size() > 32) {
        displayAction = displayAction.substr(0, 32) + "\xe2\x80\xa6"; // …
      }
      if (!raw.submapAfter.empty()) {
        displayAction += " \xe2\x86\x92 " + raw.submapAfter;
      }
      for (size_t i = 0; i < raw.chords.size(); ++i) {
        rows.push_back({
            .chord = std::move(raw.chords[i]),
            .action = i == 0 ? displayAction : "\xe2\x80\xb3", // ″ ditto
            .actionType = raw.actionType,
            .submap = raw.submap,
            .submapAfter = raw.submapAfter,
            .spawnBinary = spawn.binary,
            .spawnArgs = spawn.args,
            .keysym = raw.keysym,
            .workspaceName = raw.workspaceName,
            .modifiers = raw.modifiers,
            .useMod = raw.useMod,
            .onRelease = raw.onRelease,
        });
      }
    }

    // Collapse workspace digit runs for each workspace selector action. Group
    // binds by submap and modifiers, then check for workspace digits 1..9.
    auto collapseWorkspaceRuns = [&](KeybindAction wsAction) {
      struct RunKey {
        std::string submap;
        std::string submapAfter;
        uint32_t modifiers;
        bool useMod;
        bool operator<(const RunKey& o) const {
          if (submap != o.submap) {
            return submap < o.submap;
          }
          if (submapAfter != o.submapAfter) {
            return submapAfter < o.submapAfter;
          }
          if (modifiers != o.modifiers) {
            return modifiers < o.modifiers;
          }
          return useMod < o.useMod;
        }
      };
      std::map<RunKey, std::vector<size_t>> groups;
      for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].actionType != wsAction || rows[i].onRelease) {
          continue;
        }
        if (!rows[i].submap.empty()) {
          continue; // submaps handled separately
        }
        RunKey rk{rows[i].submap, rows[i].submapAfter, rows[i].modifiers, rows[i].useMod};
        groups[rk].push_back(i);
      }

      for (auto& [rk, indices] : groups) {
        // Check if we have the full 1..9 digit run.
        std::vector<size_t> digitIndices;
        std::vector<size_t> kpIndices;
        for (size_t idx : indices) {
          const auto& row = rows[idx];
          if (row.keysym >= XKB_KEY_1
              && row.keysym <= XKB_KEY_9
              && row.workspaceName == std::to_string(row.keysym - XKB_KEY_1 + 1)) {
            digitIndices.push_back(idx);
          } else if (row.keysym >= XKB_KEY_KP_1 && row.keysym <= XKB_KEY_KP_9) {
            kpIndices.push_back(idx);
          }
        }
        if (digitIndices.size() < 9) {
          continue; // no full run
        }

        // Build the modifier prefix for the collapsed row.
        std::string modPrefix;
        if (rk.useMod) {
          modPrefix = "Mod";
        }
        if ((rk.modifiers & WLR_MODIFIER_LOGO) != 0) {
          if (!modPrefix.empty()) {
            modPrefix += '+';
          }
          modPrefix += "Super";
        }
        if ((rk.modifiers & WLR_MODIFIER_CTRL) != 0) {
          if (!modPrefix.empty()) {
            modPrefix += '+';
          }
          modPrefix += "Ctrl";
        }
        if ((rk.modifiers & WLR_MODIFIER_ALT) != 0) {
          if (!modPrefix.empty()) {
            modPrefix += '+';
          }
          modPrefix += "Alt";
        }
        if ((rk.modifiers & WLR_MODIFIER_SHIFT) != 0) {
          if (!modPrefix.empty()) {
            modPrefix += '+';
          }
          modPrefix += "Shift";
        }
        if (!modPrefix.empty()) {
          modPrefix += '+';
        }

        // Find the action spec name.
        std::string_view specName;
        for (const auto& spec : actionSpecs()) {
          if (spec.action == wsAction) {
            specName = spec.name;
            break;
          }
        }

        // Replace the first digit index row with the collapsed version.
        rows[digitIndices[0]].chord = modPrefix
            + "1\xe2\x80\xa6"
              "9"; // 1…9
        rows[digitIndices[0]].action = std::string(specName) + " 1-9";
        if (!rk.submapAfter.empty()) {
          rows[digitIndices[0]].action += " \xe2\x86\x92 " + rk.submapAfter;
        }

        // Mark remaining digit rows and all KP rows for deletion.
        std::vector<size_t> toRemove;
        for (size_t i = 1; i < digitIndices.size(); ++i) {
          toRemove.push_back(digitIndices[i]);
        }
        for (size_t idx : kpIndices) {
          toRemove.push_back(idx);
        }
        std::ranges::sort(toRemove, std::greater<>());
        for (size_t idx : toRemove) {
          rows.erase(rows.begin() + static_cast<ptrdiff_t>(idx));
        }
      }
    };

    collapseWorkspaceRuns(KeybindAction::WorkspaceSwitch);
    collapseWorkspaceRuns(KeybindAction::ColumnMoveToWorkspace);
    collapseWorkspaceRuns(KeybindAction::WindowMoveToWorkspace);
    collapseWorkspaceRuns(KeybindAction::WindowMoveToWorkspaceSilent);

    return rows;
  }

} // namespace umbriel
