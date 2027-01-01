#include "server/ipc/handlers.h"

#include "config/action_request.h"
#include "config/change.h"
#include "config/config.h"
#include "config/store.h"
#include "core/process.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "input/global_shortcuts_controller.h"
#include "output/color_manager.h"
#include "scene/overlays.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/ipc.h"
#include "server/ipc/config_commands.h"
#include "server/ipc/desktop_snapshots.h"
#include "server/ipc/display_report.h"
#include "server/ipc/output_commands.h"
#include "server/ipc/permission_commands.h"
#include "server/ipc/session_snapshots.h"
#include "server/permissions.h"
#include "server/server.h"
#if UMBRIEL_HAS_XWAYLAND
#include "xwayland/xwayland.h"
#endif

#ifdef UMBRIEL_HARNESS
#include "server/ipc/harness_commands.h"
#endif

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    using Handler = nlohmann::json (*)(Server& server, const IpcRequest& request);

    ConfigLoadedFn applyTo(Server& server) {
      return [&server](const ConfigReloadResult& result) { server.configReload().apply(result); };
    }

    nlohmann::json lock(Server& server, const IpcRequest& /*request*/) {
      std::string error;
      if (!server.lock().request(&error)) {
        return ipcError(error);
      }
      return ipcOk(lockSnapshot(server.lock()));
    }

    nlohmann::json globalShortcutsConfigure(Server& server, const IpcRequest& /*request*/) {
      constexpr const char* editor = "umbriel-global-shortcuts-editor";
      if (resolveExecutable(editor).empty()) {
        return ipcError("global shortcut editor is not installed; install xdg-desktop-portal-umbriel with the picker");
      }
      server.launcher().spawn(
          {.command = editor, .description = "global shortcut editor", .activationToken = true, .floating = true}
      );
      return ipcOk(true);
    }

    nlohmann::json xwaylandSettings([[maybe_unused]] Server& server, const IpcRequest& request) {
      const IpcArgs args = request.args;
      if (args.size() != 2) {
        return ipcError("usage: xwayland-settings <font> <icon-theme>");
      }
      if (std::ranges::any_of(args, [](std::string_view value) {
            return value.size() > 4096 || value.find_first_of("\r\n\0", 0, 3) != std::string_view::npos;
          })) {
        return ipcError("expected single-line names of at most 4096 bytes");
      }
#if UMBRIEL_HAS_XWAYLAND
      Xwayland* xwayland = server.xwayland();
      if (xwayland != nullptr && xwayland->setXsettingsAppearance({args[0], args[1]})) {
        return ipcOk();
      }
#endif
      return ipcError("Xwayland or its XSETTINGS manager is disabled");
    }

    nlohmann::json workspaceActivate(Server& server, const IpcRequest& request) {
      const IpcArgs args = request.args;
      if (args.size() != 2 || args[0].empty() || args[1].empty()) {
        return ipcError("usage: workspace-activate <id> <output>");
      }
      Workspace* workspace = server.targets().workspaceById(args[0], args[1]);
      if (workspace == nullptr) {
        return ipcError("workspace not found on the requested output");
      }
      server.navigation().showWorkspace(*workspace);
      return ipcOk();
    }

    // The window the window actions target.
    nlohmann::json focusedWindowReply(Server& server, const IpcRequest& /*request*/) {
      const View* view = server.focus().window();
      if (view == nullptr) {
        return ipcError("no focused window");
      }
      return ipcOk(windowSnapshot(*view, server.scratchpadManager(), server.pointerHold()));
    }

    nlohmann::json color(Server& server, const IpcRequest& /*request*/) {
      const auto description = [&server](wlr_surface* root) {
        const ColorDescription* hdr = server.surfaceColors().hdrDescription(root);
        return hdr != nullptr ? hdr : server.surfaceColors().description(root);
      };
      return ipcOk(colorReport(
          server.outputs(), server.views(), server.colorManager().advertised(), *server.renderer(), description
      ));
    }

    nlohmann::json tearing(Server& server, const IpcRequest& /*request*/) {
      return ipcOk(tearingReport(server.outputs(), server.views(), server.tearingControlManager()));
    }

    nlohmann::json keyboardLayouts(Server& server, const IpcRequest& /*request*/) {
      nlohmann::json layouts = keyboardLayoutSnapshot(server.keyboards());
      return layouts.is_null() ? ipcError("no keyboard") : ipcOk(std::move(layouts));
    }

    nlohmann::json action(Server& server, const IpcRequest& request) {
      std::string error;
      const std::optional<Keybind> bind = actionFromRequest(request.fields, error);
      if (!bind) {
        return ipcError(error);
      }
      server.actions().run(*bind, &error);
      return error.empty() ? ipcOk() : ipcError(error);
    }

    // A listing command replies with the state its event family carries.
    template <IpcEvent Event> nlohmann::json listing(Server& server, const IpcRequest& /*request*/) {
      return ipcOk(ipcEventSnapshot(server, Event));
    }

    struct Entry {
      IpcCommand command;
      Handler run;
    };

    constexpr Entry kHandlerList[] = {
        {IpcCommand::Lock, &lock},
        {IpcCommand::GlobalShortcuts,
         [](Server& server, const IpcRequest&) { return globalShortcutsList(server.globalShortcuts()); }},
        {IpcCommand::GlobalShortcutsConfigure, &globalShortcutsConfigure},
        {IpcCommand::GlobalShortcutsRevoke,
         [](Server& server, const IpcRequest& request) {
           return globalShortcutsRevoke(server.globalShortcuts(), request.args);
         }},
        {IpcCommand::GlobalShortcutsEdit,
         [](Server& server, const IpcRequest& request) {
           return globalShortcutsEdit(server.globalShortcuts(), server.permissions(), server.modKey(), request.args);
         }},
        {IpcCommand::InputCapturePermissions,
         [](Server& server, const IpcRequest&) { return inputCapturePermissions(server.inputCapture()); }},
        {IpcCommand::InputCaptureRevoke,
         [](Server& server, const IpcRequest& request) {
           return inputCaptureRevoke(server.inputCapture(), request.args);
         }},
        {IpcCommand::XwaylandSettings, &xwaylandSettings},
        {IpcCommand::WorkspaceActivate, &workspaceActivate},
        {IpcCommand::OutputCreate,
         [](Server& server, const IpcRequest& request) { return outputCreate(server.outputs(), request.args); }},
        {IpcCommand::OutputDestroy,
         [](Server& server, const IpcRequest& request) { return outputDestroy(server.outputs(), request.args); }},
        {IpcCommand::ConfigReplace,
         [](Server& server, const IpcRequest& request) { return configReplace(request.args, applyTo(server)); }},
        {IpcCommand::ConfigSet,
         [](Server& server, const IpcRequest& request) {
           return configSet(configStore(), request.args, applyTo(server));
         }},
        {IpcCommand::ConfigGet,
         [](Server&, const IpcRequest& request) { return configGet(configStore(), request.args); }},
        {IpcCommand::ConfigUnset,
         [](Server& server, const IpcRequest& request) {
           return configUnset(configStore(), request.args, applyTo(server));
         }},
        {IpcCommand::ConfigDump, [](Server&, const IpcRequest&) { return configDump(configStore()); }},
        {IpcCommand::Effects,
         [](Server& server, const IpcRequest&) {
           return ipcOk(effectsSnapshot(server.effects(), server.effectSelections(), server.outputs()));
         }},
        {IpcCommand::Windows, &listing<IpcEvent::Windows>},
        {IpcCommand::FocusedWindow, &focusedWindowReply},
        {IpcCommand::Workspaces, &listing<IpcEvent::Workspaces>},
        {IpcCommand::Submap, &listing<IpcEvent::Submap>},
        {IpcCommand::Layers, &listing<IpcEvent::Layers>},
        {IpcCommand::Outputs, &listing<IpcEvent::Outputs>},
        {IpcCommand::Color, &color},
        {IpcCommand::Tearing, &tearing},
        {IpcCommand::KeyboardLayouts, &keyboardLayouts},
        {IpcCommand::DwellClickState,
         [](Server& server, const IpcRequest&) {
           return ipcOk(dwellClickSnapshot(server.cursor()->dwell().clicker()));
         }},
        {IpcCommand::Action, &action},
        {IpcCommand::Actions, [](Server&, const IpcRequest&) { return ipcOk(actionsSnapshot()); }},
        {IpcCommand::OutputPreview,
         [](Server& server, const IpcRequest& request) {
           return outputPreview(server.outputs().preview(), request.fields);
         }},
        {IpcCommand::OutputConfirm,
         [](Server& server, const IpcRequest& request) {
           return outputConfirm(server.outputs().preview(), request.fields);
         }},
        {IpcCommand::OutputRevert,
         [](Server& server, const IpcRequest& request) {
           return outputRevert(server.outputs().preview(), request.fields);
         }},
        {IpcCommand::ConfigOverrides,
         [](Server& server, const IpcRequest& request) {
           return configOverrides(configStore(), request.fields, applyTo(server));
         }},
        {IpcCommand::ConfigSchema, [](Server&, const IpcRequest&) { return configSchema(); }},
#ifdef UMBRIEL_HARNESS
        {IpcCommand::Settle, [](Server&, const IpcRequest&) { return ipcOk(); }},
        {IpcCommand::ClockFreeze,
         [](Server& server, const IpcRequest&) {
           server.animations().freeze();
           return ipcOk();
         }},
        {IpcCommand::ClockAdvance,
         [](Server& server, const IpcRequest& request) { return clockAdvance(server.animations(), request.args); }},
        {IpcCommand::ClockResume,
         [](Server& server, const IpcRequest&) {
           server.animations().resume();
           return ipcOk();
         }},
        {IpcCommand::SwipeTest,
         [](Server& server, const IpcRequest& request) {
           return swipeForTest(
               server.cursor()->wlr(), server.desktopOutputs(), server.workspaceInventory(), request.args
           );
         }},
        {IpcCommand::PinchTest,
         [](Server& server, const IpcRequest& request) { return pinchForTest(server.cursor()->wlr(), request.args); }},
        {IpcCommand::AnimationCaptureFail,
         [](Server& server, const IpcRequest& request) {
           return animationCaptureFail(server.renderer(), request.args);
         }},
        {IpcCommand::BlurCompositeSplit,
         [](Server& server, const IpcRequest& request) {
           return blurCompositeSplit(server.renderer(), server.outputs(), request.args);
         }},
        {IpcCommand::EventPacingHold,
         [](Server& server, const IpcRequest& request) {
           return eventPacingHold(server.ipc()->events(), request.args);
         }},
        {IpcCommand::RendererRecover,
         [](Server& server, const IpcRequest&) { return rendererRecover(server.renderer()); }},
        {IpcCommand::PlaneCursor,
         [](Server& server, const IpcRequest& request) { return planeCursor(server.outputs(), request.args); }},
        {IpcCommand::OutputCommitFail,
         [](Server& server, const IpcRequest& request) { return outputCommitFail(server.outputs(), request.args); }},
        {IpcCommand::OutputFrameFail,
         [](Server& server, const IpcRequest& request) { return outputFrameFail(server.outputs(), request.args); }},
        {IpcCommand::OutputPreviewTimeout,
         [](Server& server, const IpcRequest& request) {
           return outputPreviewTimeout(server.outputs().preview(), request.args);
         }},
        {IpcCommand::ConfirmationFail,
         [](Server& server, const IpcRequest& request) {
           return confirmationFail(server.overlays().confirmation(), request.args);
         }},
        {IpcCommand::EffectFrames, [](Server& server, const IpcRequest&) { return effectFrames(server.outputs()); }},
        {IpcCommand::CursorState, [](Server& server, const IpcRequest&) { return cursorState(*server.cursor()); }},
#endif
    };

    consteval auto indexHandlers() {
      std::array<Handler, std::size(kIpcCommands)> handlers{};
      for (const Entry& entry : kHandlerList) {
        Handler& slot = handlers[std::to_underlying(entry.command)];
        if (slot != nullptr) {
          throw "duplicate IPC handler";
        }
        slot = entry.run;
      }
      for (const IpcCommandSpec& spec : kIpcCommands) {
        if (ipcRunsToCompletion(spec.execution) != (handlers[std::to_underlying(spec.command)] != nullptr)) {
          throw "an IPC command needs a handler exactly when it runs to completion";
        }
      }
      return handlers;
    }

    constexpr auto kHandlers = indexHandlers();
  } // namespace

  nlohmann::json handleIpcCommand(Server& server, IpcCommand command, const IpcRequest& request) {
    return kHandlers[std::to_underlying(command)](server, request);
  }

  nlohmann::json ipcEventSnapshot(Server& server, IpcEvent event) {
    switch (event) {
    case IpcEvent::Theme:
      return themeSnapshot(config());
    case IpcEvent::Overview:
      return overviewSnapshot(server.overview());
    case IpcEvent::KeyboardLayout:
      return keyboardLayoutSnapshot(server.keyboards());
    case IpcEvent::Windows:
      return windowsSnapshot(server.views(), server.scratchpadManager(), server.pointerHold());
    case IpcEvent::Workspaces:
      return workspacesSnapshot(server.desktopOutputs(), server.workspaceInventory());
    case IpcEvent::Submap:
      return submapSnapshot(server.bindings());
    case IpcEvent::ScreenCast:
      return screenCastSnapshot(server.permissions().screenCastCommand());
    case IpcEvent::Layers:
      return layersSnapshot(server.layers().all());
    case IpcEvent::Outputs:
      return outputsSnapshot(server.outputs(), server.desktopOutputs().preferred(), server.workspaceInventory());
    case IpcEvent::SessionLock:
      return lockSnapshot(server.lock());
    }
    std::unreachable();
  }

} // namespace umbriel
