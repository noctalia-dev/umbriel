#include "focus/focus_manager.h"
#include "server/actions/handlers.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/window_commands.h"
#include "workspace/window_focus.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"
#include "workspace/workspace_inventory.h"

#include <utility>

namespace umbriel::actions {

  namespace {
    using FocusSource = ActionTargets::FocusSource;

    // The window id an action carries, or empty when it names none.
    std::string_view windowId(const Keybind& bind) {
      const auto* arg = payloadIf<WindowIdArg>(bind);
      return arg != nullptr ? std::string_view(arg->id) : std::string_view{};
    }

    std::expected<View*, std::string> opacityTarget(Server& server, std::string_view id) {
      return server.targets().client(id).and_then([](View* view) {
        return view != nullptr ? std::expected<View*, std::string>(view)
                               : std::unexpected(std::string("no focused window"));
      });
    }
  } // namespace

  bool closeWindow(Server& server, const Keybind& bind, std::string* error) {
    const auto target = server.targets().client(windowId(bind));
    if (!target) {
      return decline(error, target.error());
    }
    if (View* view = *target) {
      view->role().close();
    }
    return true;
  }

  bool killWindow(Server& server, const Keybind& bind, std::string* error) {
    const auto target = server.targets().client(windowId(bind));
    if (!target) {
      return reject(error, target.error());
    }
    if (View* view = *target) {
      if (auto result = view->role().kill(); !result) {
        return reject(error, std::move(result.error()));
      }
    }
    return true;
  }

  bool minimizeWindow(Server& server, const Keybind& bind, std::string* error) {
    const std::string_view id = windowId(bind);
    const auto target = server.targets().placement(id);
    if (!target) {
      return id.empty() || reject(error, target.error());
    }
    View* view = *target;
    if (view->minimize().minimized()) {
      return true;
    }
    if (!view->minimize().eligible()) {
      return reject(error, "window-minimize needs a floating, unpinned window on a workspace");
    }
    if (!view->minimize().request()) {
      return reject(error, "window-minimize cannot hide a fullscreen window or one being moved or resized");
    }
    return true;
  }

  bool restoreMinimized(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    const Workspace* workspace = server.workspaceInventory().active();
    if (View* view = workspace != nullptr ? lastMinimizedWindow(*workspace) : nullptr) {
      server.navigation().activateWindow(*view);
    }
    return true;
  }

  bool setOpacity(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WindowOpacitySetArg>(bind);
    if (arg == nullptr) {
      return reject(error, "action carries no opacity argument");
    }
    const auto target = opacityTarget(server, arg->id);
    if (!target) {
      return reject(error, target.error());
    }
    if (arg->opacity.has_value()) {
      (*target)->opacity().setOverride(*arg->opacity);
    } else {
      (*target)->opacity().clearOverride();
    }
    return true;
  }

  bool modifyOpacity(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WindowOpacityModifyArg>(bind);
    if (arg == nullptr) {
      return reject(error, "action carries no opacity delta");
    }
    const auto target = opacityTarget(server, arg->id);
    if (!target) {
      return reject(error, target.error());
    }
    (*target)->opacity().modifyOverride(arg->delta);
    return true;
  }

  bool toggleMaximize(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (Workspace* workspace = server.targets().workspace()) {
      umbriel::toggleMaximize(*workspace);
    }
    return true;
  }

  bool toggleMaximizeToEdges(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (Workspace* workspace = server.targets().workspace()) {
      umbriel::toggleMaximizeToEdges(*workspace);
    }
    return true;
  }

  bool toggleFullscreen(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (Workspace* workspace = server.targets().workspace()) {
      server.navigation().sceneChanged(umbriel::toggleFullscreen(*workspace));
    }
    return true;
  }

  bool toggleWindowedFullscreen(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (View* view = server.targets().focusedPlacement(FocusSource::Layout); view != nullptr && view->mapped()) {
      view->fullscreen().toggleWindowed();
    }
    return true;
  }

  bool toggleFloating(Server& server, const Keybind& bind, std::string* error) {
    const std::string_view id = windowId(bind);
    const auto named = id.empty() ? std::expected<View*, std::string>(nullptr) : server.targets().placement(id);
    if (!named) {
      return decline(error, named.error());
    }
    Workspace* workspace = *named != nullptr ? (*named)->workspace() : server.targets().workspace();
    if (workspace != nullptr && workspace->layoutMode() == LayoutMode::Stacking) {
      return reject(error, "window-toggle-floating needs a tiling layout");
    }
    if (*named != nullptr) {
      (*named)->placement().toggleFloating(false);
    } else if (workspace != nullptr) {
      umbriel::toggleFloating(*workspace);
    }
    return true;
  }

  bool togglePinned(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (View* view = server.targets().focusedPlacement()) {
      toggleWindowPinned(*view, *server.scratchpadManager(), server.workspaceInventory());
    }
    return true;
  }

  bool setRegion(Server& server, const Keybind& bind, std::string* error) {
    View* view = server.targets().focusedPlacement(FocusSource::Layout);
    if (view == nullptr
        || view->placement().tiled()
        || view->workspace() == nullptr
        || view->workspace()->layoutMode() != LayoutMode::Stacking) {
      return reject(error, "window-set-region needs a floating window in the stacking layout");
    }
    const auto* arg = payloadIf<WindowRegionArg>(bind);
    if (arg == nullptr || !view->region().set(arg->region)) {
      return reject(
          error, "window-set-region: the window cannot fit that region or its current state prevents placement"
      );
    }
    return true;
  }

  bool clearRegion(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (View* view = server.targets().focusedPlacement(FocusSource::Layout)) {
      view->region().clear();
    }
    return true;
  }

  bool centerWindow(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (View* view = server.targets().focusedPlacement(FocusSource::Layout)) {
      server.navigation().carryPointer([view] {
        view->floatingGeometry().center();
        return true;
      });
    }
    return true;
  }

  bool moveWindowTo(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WindowMoveToArg>(bind);
    if (arg == nullptr) {
      return true;
    }
    const auto target = server.targets().placement(arg->id);
    if (!target) {
      return reject(error, target.error());
    }
    server.navigation().carryPointer([&] {
      (*target)->floatingGeometry().moveTo(arg->position);
      return true;
    });
    return true;
  }

  bool moveWindowBy(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WindowMoveByArg>(bind);
    if (arg == nullptr) {
      return true;
    }
    const auto target = server.targets().placement(arg->id);
    if (!target) {
      return reject(error, target.error());
    }
    server.navigation().carryPointer([&] {
      (*target)->floatingGeometry().moveBy(arg->deltaX, arg->deltaY);
      return true;
    });
    return true;
  }

} // namespace umbriel::actions
