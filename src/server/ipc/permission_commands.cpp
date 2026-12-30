#include "server/ipc/permission_commands.h"

#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "server/permissions.h"

#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    std::string_view shortcutSourceName(GlobalShortcutSource source) {
      switch (source) {
      case GlobalShortcutSource::None:
        return "none";
      case GlobalShortcutSource::Config:
        return "config";
      case GlobalShortcutSource::Stored:
        return "stored";
      case GlobalShortcutSource::Preferred:
        return "preferred";
      }
      std::unreachable();
    }

    std::string_view shortcutConflictName(GlobalShortcutConflict conflict) {
      switch (conflict) {
      case GlobalShortcutConflict::None:
        return "none";
      case GlobalShortcutConflict::Unassigned:
        return "unassigned";
      case GlobalShortcutConflict::Disabled:
        return "disabled";
      case GlobalShortcutConflict::Reserved:
        return "reserved";
      case GlobalShortcutConflict::InUse:
        return "in_use";
      }
      std::unreachable();
    }

    nlohmann::json shortcutTriggerJson(const std::optional<GlobalShortcutTrigger>& trigger) {
      return trigger ? nlohmann::json(describeGlobalShortcutTrigger(*trigger)) : nlohmann::json(nullptr);
    }

  } // namespace

  nlohmann::json globalShortcutsList(const GlobalShortcuts* shortcuts) {
    auto applications = nlohmann::json::array();
    if (shortcuts != nullptr) {
      const auto inspected = shortcuts->inspect();
      if (!inspected) {
        return ipcError("unable to read global shortcut state");
      }
      for (const auto& application : *inspected) {
        auto entries = nlohmann::json::array();
        for (const auto& entry : application.shortcuts) {
          const auto& shortcut = entry.shortcut;
          entries.push_back(
              {{"id", shortcut.id},
               {"description", shortcut.description},
               {"trigger", shortcutTriggerJson(shortcut.trigger)},
               {"candidate", shortcutTriggerJson(shortcut.candidate)},
               {"source", shortcutSourceName(shortcut.source)},
               {"conflict", shortcutConflictName(shortcut.conflict)},
               {"session", entry.session ? nlohmann::json(*entry.session) : nlohmann::json(nullptr)},
               {"pending", entry.pending}}
          );
        }
        applications.push_back(
            {{"application", application.application}, {"live", application.live}, {"shortcuts", std::move(entries)}}
        );
      }
    }
    return ipcOk(std::move(applications));
  }

  nlohmann::json globalShortcutsRevoke(GlobalShortcuts* shortcuts, IpcArgs args) {
    if (args.size() != 1 || !validGlobalShortcutId(args.front())) {
      return ipcError("usage: global-shortcuts-revoke <application|all>");
    }
    if (shortcuts == nullptr) {
      return ipcError("global shortcuts unavailable");
    }
    if (!shortcuts->revoke(args.front())) {
      return ipcError("unable to save global shortcut revocation; matching live sessions were stopped");
    }
    return ipcOk(true);
  }

  nlohmann::json
  globalShortcutsEdit(GlobalShortcuts* shortcuts, Permissions& permissions, uint32_t modKey, IpcArgs args) {
    if (args.size() < 3 || args.size() % 2 == 0 || (args.size() - 1) / 2 > kMaxGlobalShortcuts) {
      return ipcError("usage: global-shortcuts-edit <application> <id> <chord> [<id> <chord> ...]");
    }
    std::vector<GlobalShortcut> assignments;
    for (size_t i = 1; i < args.size(); i += 2) {
      std::optional<GlobalShortcutTrigger> trigger;
      if (!args[i + 1].empty()) {
        trigger = parseGlobalShortcutOverride(args[i + 1], modKey);
        if (!trigger) {
          return ipcError("invalid shortcut chord");
        }
      }
      assignments.push_back({args[i], {}, trigger});
    }
    auto edit = shortcuts != nullptr ? shortcuts->prepareEdit(args.front(), assignments) : std::nullopt;
    if (!edit) {
      return ipcError("no editable approved shortcuts match the proposed changes");
    }
    if (!permissions.requestGlobalShortcutEdit(std::move(*edit))) {
      return ipcError("unable to show shortcut review");
    }
    return ipcOk(true);
  }

  nlohmann::json inputCapturePermissions(InputCapture* capture) {
    auto result = nlohmann::json::array();
    if (capture != nullptr) {
      for (const auto& permission : capture->permissions()) {
        result.push_back(
            {{"id", permission.id},
             {"application", permission.application},
             {"capabilities", permission.capabilities},
             {"persist_mode", permission.persistMode}}
        );
      }
    }
    return ipcOk(std::move(result));
  }

  nlohmann::json inputCaptureRevoke(InputCapture* capture, IpcArgs args) {
    if (args.size() != 1 || args.front().empty() || args.front().find_first_of(" \t\r\n") != std::string::npos) {
      return ipcError("usage: input-capture-revoke <id|all>");
    }
    if (capture == nullptr || !capture->revokePermission(args.front())) {
      return ipcError("unable to revoke input capture permission (invalid id or state write failed)");
    }
    return ipcOk(true);
  }

} // namespace umbriel
