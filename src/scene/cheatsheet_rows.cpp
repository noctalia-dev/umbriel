#include "scene/cheatsheet_rows.h"

#include "config/chord.h"

// clang-format off
// See chord.cpp: <cmath> must precede the wayland chain.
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
    const auto& name = std::get<umbriel::WorkspaceName>(reference).value;
    return umbriel::allDigits(name) ? "--name " + name : name;
  }

  // Appends a ` <flag> <value>` qualifier, without a leading space when `text` is still empty.
  void appendFlag(std::string& text, std::string_view flag, const std::string& value) {
    if (value.empty()) {
      return;
    }
    if (!text.empty()) {
      text += ' ';
    }
    text += std::format("{} {}", flag, value);
  }

  std::string workspaceText(const umbriel::WorkspaceArg& workspace) {
    std::string text = workspaceReferenceLabel(workspace.reference);
    appendFlag(text, umbriel::kActionFlagOutputWord, workspace.output);
    if (workspace.create) {
      text += std::format(" {}", umbriel::kActionFlagCreateWord);
    }
    if (workspace.pull) {
      text += std::format(" {}", umbriel::kActionFlagPullWord);
    }
    return text;
  }

  // Empty unless the bind targets a workspace. Used to collapse the runs of
  // per-digit positional workspace binds into a single row.
  std::string workspaceSelectorName(const umbriel::Keybind& bind) {
    const auto* workspace = umbriel::payloadIf<umbriel::WorkspaceArg>(bind);
    return workspace != nullptr ? workspaceReferenceLabel(workspace->reference) : std::string{};
  }

  // The arguments a payload displays, empty when it only holds defaults. One overload per payload, so a new one fails
  // to compile until it has a display form.
  struct ArgumentText {
    umbriel::ActionArgKind kind;

    std::string operator()(const std::monostate&) const { return {}; }
    std::string operator()(const umbriel::SpawnArg& arg) const { return arg.command; }
    std::string operator()(const umbriel::ScreenshotArg& arg) const { return umbriel::screenshotArgText(arg); }
    std::string operator()(const umbriel::SubmapArg& arg) const { return arg.name.empty() ? "unnamed" : arg.name; }
    std::string operator()(const umbriel::FractionArg& arg) const {
      return kind == umbriel::ActionArgKind::FractionDelta ? std::format("{:+.2g}", arg.fraction)
                                                           : std::format("{:.2g}", arg.fraction);
    }
    std::string operator()(const umbriel::WorkspaceArg& arg) const { return workspaceText(arg); }
    std::string operator()(const umbriel::OutputArg& arg) const { return arg.output; }
    std::string operator()(const umbriel::ScratchpadArg& arg) const { return arg.name; }
    std::string operator()(const umbriel::WindowIdArg& arg) const { return arg.id; }
    std::string operator()(const umbriel::LayoutModeArg& arg) const {
      if (arg.mode) {
        return std::string(umbriel::layoutModeName(*arg.mode));
      }
      std::string text(umbriel::kLayoutModeToggleWord);
      for (const auto mode : arg.toggleSequence) {
        text += ' ';
        text += umbriel::layoutModeName(mode);
      }
      return text;
    }
    std::string operator()(const umbriel::ArrangeLayoutArg& arg) const {
      return std::string(umbriel::layoutModeName(arg.mode));
    }
    std::string operator()(const umbriel::ColumnDisplayArg& arg) const {
      return std::string(umbriel::columnDisplayName(arg.display));
    }
    std::string operator()(const umbriel::IndexArg& arg) const { return std::to_string(arg.index); }
    std::string operator()(const umbriel::QuitArg& arg) const {
      return arg.skipConfirmation ? std::string(umbriel::kSkipConfirmationWord) : std::string{};
    }
    std::string operator()(const umbriel::OverviewModeArg& arg) const {
      return arg.spread ? std::string(umbriel::kOverviewSpreadWord) : std::string{};
    }
    std::string operator()(const umbriel::WindowSwitcherArg& arg) const {
      if (!arg.reverse) {
        return arg.scope;
      }
      return std::format("{}{}{}", arg.scope, arg.scope.empty() ? "" : " ", umbriel::kSwitcherReverse);
    }
    std::string operator()(const umbriel::EffectWindowArg& arg) const {
      return withFlag(arg.name, umbriel::kActionFlagWindowWord, arg.id);
    }
    std::string operator()(const umbriel::EffectScreenArg& arg) const {
      return withFlag(arg.name, umbriel::kActionFlagOutputWord, arg.output);
    }
    std::string operator()(const umbriel::EffectCursorArg& arg) const { return arg.name; }
    std::string operator()(const umbriel::SdrWhiteArg& arg) const {
      return withFlag(std::format("{:g}", arg.nits), umbriel::kActionFlagOutputWord, arg.output);
    }
    std::string operator()(const umbriel::WindowMoveToArg& arg) const {
      return withFlag(
          std::format(
              "{} {} {}", umbriel::windowPositionAnchorName(arg.position.anchor), arg.position.x, arg.position.y
          ),
          umbriel::kActionFlagWindowWord, arg.id
      );
    }
    std::string operator()(const umbriel::WindowMoveByArg& arg) const {
      return withFlag(std::format("{} {}", arg.deltaX, arg.deltaY), umbriel::kActionFlagWindowWord, arg.id);
    }
    std::string operator()(const umbriel::WindowMoveSplitArg& arg) const {
      return std::format("{:.2g} {:.2g}", arg.deltaX, arg.deltaY);
    }
    std::string operator()(const umbriel::WindowOpacitySetArg& arg) const {
      return withFlag(
          arg.opacity ? std::format("{:g}", *arg.opacity) : std::string(umbriel::kOpacityResetWord),
          umbriel::kActionFlagWindowWord, arg.id
      );
    }
    std::string operator()(const umbriel::WindowOpacityModifyArg& arg) const {
      return withFlag(std::format("{:+g}", arg.delta), umbriel::kActionFlagWindowWord, arg.id);
    }
    std::string operator()(const umbriel::WindowRegionArg& arg) const {
      return std::string(umbriel::windowRegionName(arg.region));
    }
    std::string operator()(const umbriel::DwellClickModeArg& arg) const {
      return std::string(umbriel::dwellClickModeName(arg.mode));
    }
    std::string operator()(const umbriel::WorkspaceMoveToOutputArg& arg) const {
      return arg.workspace ? std::format("{} {}", arg.destination, workspaceText(*arg.workspace)) : arg.destination;
    }
    std::string operator()(const umbriel::WorkspaceReturnHomeArg& arg) const {
      if (arg.all) {
        return std::string(umbriel::kActionFlagAllWord);
      }
      return arg.workspace ? workspaceText(*arg.workspace) : std::string{};
    }

  private:
    static std::string withFlag(std::string text, std::string_view flag, const std::string& value) {
      appendFlag(text, flag, value);
      return text;
    }
  };

  std::string actionLabel(const umbriel::ActionSpec& spec, const umbriel::Keybind& bind) {
    const std::string arguments = std::visit(ArgumentText{.kind = spec.argKind}, bind.payload);
    return arguments.empty() ? std::string(spec.name) : std::format("{} {}", spec.name, arguments);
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

  std::vector<CheatsheetRow> buildCheatsheetRows(std::span<const Keybind> keybinds) {

    // Collect rows, merging keybinds with identical action into one group. Each group becomes multiple display rows:
    // first shows the action, subsequent rows show the chord with a dim ditto mark.
    struct RawRow {
      std::vector<std::string> chords;
      std::string actionStr;
      KeybindAction actionType;
      ActionGroup group;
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
      const ActionSpec* spec = findActionSpec(bind.action);
      if (spec == nullptr) {
        continue;
      }

      std::string chord = buildChordLabel(bind);
      std::string aLabel = actionLabel(*spec, bind);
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
            .group = spec->group,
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
            .group = raw.group,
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

        // Replace the first digit index row with the collapsed version.
        rows[digitIndices[0]].chord = modPrefix
            + "1\xe2\x80\xa6"
              "9"; // 1…9
        rows[digitIndices[0]].action = std::format("{} 1-9", findActionSpec(wsAction)->name);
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
