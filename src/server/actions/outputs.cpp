#include "config/action_args.h"
#include "config/config.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "output/output.h"
#include "output/output_zoom.h"
#include "server/actions/handlers.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"
#include "workspace/workspace_commands.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <expected>

namespace umbriel::actions {

  namespace {
    using OutputResult = std::expected<DesktopOutput*, std::string>;

    std::expected<Workspace*, std::string> activeOn(Server& server, const DesktopOutput& output) {
      const WorkspaceGroup* group = server.workspaceInventory().groupOn(&output);
      if (Workspace* active = group != nullptr ? group->active() : nullptr) {
        return active;
      }
      return std::unexpected(std::string("output has no workspace"));
    }

    bool focusOutput(Server& server, const OutputResult& output, std::string* error) {
      if (!output) {
        return reject(error, output.error());
      }
      server.navigation().focusOutput(**output);
      return true;
    }

    // A scratchpad roams between outputs as a unit, so its windows stay with it.
    bool sendWindow(Server& server, const OutputResult& output, std::string* error) {
      const auto target = output.and_then([&](DesktopOutput* to) { return activeOn(server, *to); });
      if (!target) {
        return reject(error, target.error());
      }
      View* view = server.targets().focusedPlacement(ActionTargets::FocusSource::Layout);
      if (view != nullptr
          && moveWindowToWorkspace(*view, **target, true, *server.scratchpadManager(), server.focus())) {
        server.navigation().followWindow(*view);
      }
      return true;
    }

    bool sendWorkspaceTo(Server& server, Workspace* workspace, const OutputResult& output, std::string* error) {
      if (!output) {
        return reject(error, output.error());
      }
      if (workspace == nullptr || server.workspaceInventory().groupOn(*output) == nullptr) {
        return reject(error, "output has no workspace");
      }
      if (!workspace->attached()) {
        return reject(error, "workspace is not attached to any output");
      }
      if (workspace->group()->output() == *output) {
        return true;
      }
      if (const auto sent = sendWorkspace(*workspace, **output, server.workspaceInventory(), server.focus()); !sent) {
        return decline(error, sent.error());
      }
      server.navigation().pointerToOutput(**output);
      return true;
    }

    bool swapActiveWindows(Server& server, const OutputResult& output, std::string* error) {
      if (!output) {
        return reject(error, output.error());
      }
      const auto source = activeOn(server, *server.desktopOutputs().preferred());
      const auto target = activeOn(server, **output);
      if (!source || !target) {
        return reject(error, "output has no active workspace");
      }
      if (View* followed = swapWindows(**source, **target, config().input.cursor.followsFocus, server.focus())) {
        server.navigation().followWindow(*followed);
      }
      return true;
    }

    // Workspace actions step from the pointer output, window actions from the focused window's.
    OutputResult besidePointer(Server& server, wlr_direction direction) {
      return server.targets().outputTowards(direction, server.desktopOutputs().preferred());
    }
    OutputResult afterPointer(Server& server, int step) {
      return server.targets().outputAfter(step, server.desktopOutputs().preferred());
    }
    OutputResult besideFocus(Server& server, wlr_direction direction) {
      return server.targets().outputTowards(direction, server.targets().output());
    }
    OutputResult afterFocus(Server& server, int step) {
      return server.targets().outputAfter(step, server.targets().output());
    }
  } // namespace

  bool focusOutputTowards(Server& server, const Keybind& /*bind*/, std::string* error, wlr_direction direction) {
    return focusOutput(server, besideFocus(server, direction), error);
  }

  bool focusOutputStep(Server& server, const Keybind& /*bind*/, std::string* error, int step) {
    return focusOutput(server, afterFocus(server, step), error);
  }

  bool sendWindowToOutputTowards(Server& server, const Keybind& /*bind*/, std::string* error, wlr_direction direction) {
    return server.focus().scratchpadHoldsFocus() || sendWindow(server, besideFocus(server, direction), error);
  }

  bool sendWindowToOutputStep(Server& server, const Keybind& /*bind*/, std::string* error, int step) {
    return server.focus().scratchpadHoldsFocus() || sendWindow(server, afterFocus(server, step), error);
  }

  bool sendColumnToOutputTowards(Server& server, const Keybind& /*bind*/, std::string* error, wlr_direction direction) {
    if (server.focus().scratchpadHoldsFocus()) {
      return true;
    }
    const auto target =
        besideFocus(server, direction).and_then([&](DesktopOutput* to) { return activeOn(server, *to); });
    if (!target) {
      return reject(error, target.error());
    }
    Workspace* source = server.targets().workspace();
    if (View* followed = source != nullptr
            ? moveColumnToWorkspace(*source, **target, direction, *server.scratchpadManager(), server.focus())
            : nullptr) {
      server.navigation().followWindow(*followed);
    }
    return true;
  }

  bool sendWorkspaceToOutput(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WorkspaceMoveToOutputArg>(bind);
    if (arg == nullptr) {
      return reject(error, "action carries no workspace transfer target");
    }
    const OutputResult target = arg->destination == kCurrentOutputWord
        ? OutputResult(server.desktopOutputs().preferred())
        : server.targets().uniqueOutput(arg->destination);
    if (!target) {
      return reject(error, target.error());
    }
    if (*target == nullptr || !(*target)->desktopEnabled() || !(*target)->wlr()->enabled) {
      return reject(error, "output is not available: " + arg->destination);
    }
    const auto workspace = arg->workspace
        ? server.targets().anyWorkspace(*arg->workspace)
        : std::expected<Workspace*, std::string>(server.workspaceInventory().active());
    return workspace ? sendWorkspaceTo(server, *workspace, target, error) : reject(error, workspace.error());
  }

  bool
  sendWorkspaceToOutputTowards(Server& server, const Keybind& /*bind*/, std::string* error, wlr_direction direction) {
    return sendWorkspaceTo(server, server.workspaceInventory().active(), besidePointer(server, direction), error);
  }

  bool sendWorkspaceToOutputStep(Server& server, const Keybind& /*bind*/, std::string* error, int step) {
    return sendWorkspaceTo(server, server.workspaceInventory().active(), afterPointer(server, step), error);
  }

  bool swapOutputTowards(Server& server, const Keybind& /*bind*/, std::string* error, wlr_direction direction) {
    return swapActiveWindows(server, besidePointer(server, direction), error);
  }

  bool swapOutputStep(Server& server, const Keybind& /*bind*/, std::string* error, int step) {
    return swapActiveWindows(server, afterPointer(server, step), error);
  }

  bool setOutputPower(Server& server, const Keybind& bind, std::string* error, bool powered) {
    const auto* arg = payloadIf<OutputArg>(bind);
    const std::string requested = arg != nullptr ? arg->output : std::string{};
    const auto outputs = server.targets().outputsNamed(requested);
    if (outputs.empty()) {
      return reject(error, "unknown output: " + requested);
    }
    bool changed = false;
    for (DesktopOutput* output : outputs) {
      if (!output->desktopEnabled()) {
        if (!requested.empty()) {
          return reject(error, "output is disabled: " + requested);
        }
        continue;
      }
      if (!server.outputs().setPowered(*Output::from(output), powered)) {
        const char* name = output->wlr()->name;
        return reject(error, "failed to change output power: " + std::string(name != nullptr ? name : "unknown"));
      }
      changed = true;
    }
    return changed || reject(error, "no enabled outputs");
  }

  namespace {
    std::expected<Output*, std::string> enablementTarget(Server& server, const Keybind& bind) {
      const auto* arg = payloadIf<OutputArg>(bind);
      if (arg == nullptr || arg->output.empty()) {
        return std::unexpected(std::string("output name is required"));
      }
      return server.targets().uniqueOutput(arg->output).transform([](DesktopOutput* output) {
        return Output::from(output);
      });
    }

    bool enable(Server& server, Output& output, bool enabled, const Keybind& bind, std::string* error) {
      return server.outputs().setEnabled(output, enabled)
          || reject(error, "failed to change logical output state: " + payloadIf<OutputArg>(bind)->output);
    }
  } // namespace

  bool toggleOutput(Server& server, const Keybind& bind, std::string* error) {
    const auto target = enablementTarget(server, bind);
    return target ? enable(server, **target, !(*target)->desktopEnabled(), bind, error) : reject(error, target.error());
  }

  bool setOutputEnabled(Server& server, const Keybind& bind, std::string* error, bool enabled) {
    const auto target = enablementTarget(server, bind);
    return target ? enable(server, **target, enabled, bind, error) : reject(error, target.error());
  }

  bool setSdrWhite(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<SdrWhiteArg>(bind);
    if (arg == nullptr) {
      return reject(error, "action carries no sdr white level");
    }
    const auto output = server.targets().outputOrFocused(arg->output);
    if (!output) {
      return reject(error, output.error());
    }
    Output::from(*output)->color().setRuntimeSdrWhite(static_cast<float>(arg->nits));
    return true;
  }

  namespace {
    // Null when no output is under the pointer.
    OutputZoom* zoomUnderPointer(Server& server) {
      const wlr_cursor* pointer = server.cursor()->wlr();
      DesktopOutput* output = server.desktopOutputs().at(pointer->x, pointer->y);
      return output != nullptr ? &Output::from(output)->zoom() : nullptr;
    }
  } // namespace

  bool zoom(Server& server, const Keybind& /*bind*/, std::string* error, int direction) {
    OutputZoom* zoom = zoomUnderPointer(server);
    if (zoom == nullptr) {
      return reject(error, "no output under the pointer");
    }
    zoom->step(direction, server.cursor()->wlr()->x, server.cursor()->wlr()->y);
    return true;
  }

  bool resetZoom(Server& server, const Keybind& /*bind*/, std::string* error) {
    OutputZoom* zoom = zoomUnderPointer(server);
    if (zoom == nullptr) {
      return reject(error, "no output under the pointer");
    }
    zoom->reset();
    return true;
  }

} // namespace umbriel::actions
