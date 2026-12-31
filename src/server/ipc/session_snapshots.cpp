#include "server/ipc/session_snapshots.h"

#include "config/config.h"
#include "core/color.h"
#include "input/bindings.h"
#include "input/dwell.h"
#include "input/keyboards.h"
#include "overview/overview.h"
#include "scene/cheatsheet_rows.h"
#include "server/lock_controller.h"
#include "server/permissions.h"

#include <array>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <utility>

namespace umbriel {

  nlohmann::json themeSnapshot(const Config& config) {
    const auto& colors = config.colors;
    return {
        {"background", rgbaHex(colors.background)},
        {"text_primary", rgbaHex(colors.textPrimary)},
        {"text_muted", rgbaHex(colors.textMuted)},
        {"accent_primary", rgbaHex(colors.accentPrimary)},
        {"accent_secondary", rgbaHex(colors.accentSecondary)},
        {"warning", rgbaHex(colors.warning)},
        {"error", rgbaHex(colors.error)},
        {"insert_hint", rgbaHex(colors.insertHint)},
        {"backdrop", rgbaHex(colors.backdrop)},
        {"shadow", rgbaHex(colors.shadow)},
        {"border",
         {
             {"focused", rgbaHex(colors.border.focused)},
             {"unfocused", rgbaHex(colors.border.unfocused)},
             {"outer", rgbaHex(colors.border.outer)},
         }},
        {"overview",
         {
             {"background_tint", rgbaHex(colors.overview.backgroundTint)},
             {"workspace_background", rgbaHex(colors.overview.workspaceBackground)},
             {"badge", rgbaHex(colors.overview.badge)},
             {"shadow", rgbaHex(colors.overview.shadow.value_or(colors.shadow))},
         }},
        {"corner_radius", config.appearance.cornerRadius},
    };
  }

  nlohmann::json overviewSnapshot(const Overview* overview) {
    const bool switching = overview != nullptr && overview->switching();
    const bool spread = overview != nullptr && overview->spread();
    return {
        {"open", overview != nullptr && overview->interactive()},
        {"mode",
         switching    ? "switcher"
             : spread ? "spread"
                      : "workspaces"},
    };
  }

  nlohmann::json keyboardLayoutSnapshot(const Keyboards& keyboards) {
    const auto state = keyboards.layoutState();
    if (!state) {
      return nullptr;
    }
    return {{"names", state->names}, {"current_index", state->currentIndex}};
  }

  nlohmann::json dwellClickSnapshot(const DwellClicker& clicker) {
    const DwellClickState state = clicker.state();
    return {
        {"enabled", state.enabled},
        {"mode", dwellClickModeName(state.mode)},
        {"default_mode", dwellClickModeName(state.defaultMode)},
        {"mode_locked", state.modeLocked},
        {"dragging", state.dragging},
    };
  }

  nlohmann::json submapSnapshot(const Bindings& bindings) {
    return bindings.inSubmap() ? nlohmann::json(bindings.activeSubmap()) : nlohmann::json(nullptr);
  }

  nlohmann::json lockSnapshot(const LockController& lock) {
    constexpr std::array kStates{"unlocked", "pending", "locked"};
    return {{"id", lock.cycle()}, {"state", kStates[static_cast<size_t>(lock.state())]}, {"logind", lock.hintOwner()}};
  }

  nlohmann::json screenCastSnapshot(const ScreenCastCommand& command) {
    nlohmann::json data{{"serial", command.serial}};
    switch (command.kind) {
    case ScreenCastCommandKind::Clear:
      data["kind"] = "clear";
      break;
    case ScreenCastCommandKind::SetOutput:
      data["kind"] = "output";
      data["output"] = command.value;
      break;
    case ScreenCastCommandKind::SetWindow:
      data["kind"] = "window";
      data["identifier"] = command.value;
      break;
    case ScreenCastCommandKind::FollowWindow:
      data["kind"] = "follow_window";
      break;
    case ScreenCastCommandKind::FollowOutput:
      data["kind"] = "follow_output";
      break;
    case ScreenCastCommandKind::FollowStop:
      data["kind"] = "follow_stop";
      break;
    }
    return data;
  }

  nlohmann::json actionsSnapshot() {
    auto list = nlohmann::json::array();
    for (const ActionGroup group : actionGroups()) {
      for (const ActionSpec& spec : actionSpecs()) {
        if (spec.group == group) {
          list.push_back(
              {{"name", spec.name},
               {"arguments", actionArgSpec(spec.argKind).usage},
               {"summary", spec.summary},
               {"group", actionGroupTitle(group)}}
          );
        }
      }
    }
    return list;
  }

} // namespace umbriel
