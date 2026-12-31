#include "layout/layout.h"

#include "config/config.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "server/actions/handlers.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/floating_arrangement.h"
#include "workspace/scratchpad.h"
#include "workspace/window_commands.h"
#include "workspace/window_focus.h"
#include "workspace/window_resize.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"
#include "workspace/workspace_commands.h"

#include <optional>

namespace umbriel::actions {

  namespace {
    // Runs a command that may move the focused window of the workspace the action addresses.
    template <typename Move> bool moving(Server& server, Move move) {
      if (Workspace* workspace = server.targets().workspace()) {
        server.navigation().carryPointer([&] { return move(*workspace); });
      }
      return true;
    }

    // The same for one that also brings other windows under the pointer.
    template <typename Move> bool rearranging(Server& server, Move move) {
      return moving(server, [&](Workspace& workspace) { return server.navigation().sceneChanged(move(workspace)); });
    }

    // Runs a command that resizes tiles around the focused window, which stays where it is.
    template <typename Resize> bool resizing(Server& server, Resize resize) {
      if (Workspace* workspace = server.targets().workspace()) {
        server.navigation().sceneChanged(resize(*workspace));
      }
      return true;
    }

    bool resizingBy(Server& server, const Keybind& bind, bool (*resize)(Workspace&, double)) {
      const auto* arg = payloadIf<FractionArg>(bind);
      return arg == nullptr || resizing(server, [&](Workspace& workspace) { return resize(workspace, arg->fraction); });
    }

    bool setTabbed(Server& server, std::string* error, std::optional<bool> tabbed) {
      Workspace* workspace = server.targets().workspace();
      if (workspace == nullptr) {
        return true;
      }
      if (workspace->layout().tabbedContainers() == nullptr) {
        return reject(error, "tabs need a layout with columns: scrolling or master");
      }
      setColumnTabbed(*workspace, tabbed);
      return true;
    }

    bool setBar(Server& server, std::optional<bool> shown) {
      if (Workspace* workspace = server.targets().workspace()) {
        setTabBar(*workspace, shown);
      }
      return true;
    }
  } // namespace

  bool moveWindow(Server& server, const Keybind& /*bind*/, std::string* /*error*/, wlr_direction direction) {
    const auto move = [direction](Workspace& workspace) { return moveWindowTowards(workspace, direction); };
    return isHorizontal(direction) ? rearranging(server, move) : moving(server, move);
  }

  bool moveWindowOrOutput(Server& server, const Keybind& bind, std::string* error, wlr_direction direction) {
    if (Workspace* workspace = server.targets().workspace()) {
      const View* focused = workspace->focusedView();
      const bool asColumn = isHorizontal(direction) && (focused == nullptr || !focused->placement().floating());
      const bool moved = server.navigation().carryPointer([&] {
        return asColumn ? umbriel::moveColumn(*workspace, stepOf(direction)) : moveWindowTowards(*workspace, direction);
      });
      if (moved) {
        return true;
      }
    }
    return sendColumnToOutputTowards(server, bind, error, direction);
  }

  bool moveWindowOrWorkspace(Server& server, const Keybind& /*bind*/, std::string* /*error*/, wlr_direction direction) {
    Workspace* source = server.targets().workspace();
    if (source == nullptr || server.navigation().carryPointer([&] { return moveWindowTowards(*source, direction); })) {
      return true;
    }
    Workspace* target = steppedWorkspace(*source, stepOf(direction));
    View* view = source->focusedView();
    if (target != nullptr
        && view != nullptr
        && moveWindowToWorkspace(*view, *target, true, *server.scratchpadManager(), server.focus())) {
      server.navigation().followWindow(*view);
    }
    return true;
  }

  bool moveColumn(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return rearranging(server, [step](Workspace& workspace) { return umbriel::moveColumn(workspace, step); });
  }

  bool moveColumnToEnd(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return moving(server, [step](Workspace& workspace) { return umbriel::moveColumnToEnd(workspace, step); });
  }

  bool consumeWindow(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return rearranging(server, [step](Workspace& workspace) { return umbriel::consumeWindow(workspace, step); });
  }

  bool consumeOrExpelWindow(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return rearranging(server, [step](Workspace& workspace) {
      return expelWindow(workspace, step) || umbriel::consumeWindow(workspace, step);
    });
  }

  bool consumeNeighbor(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return resizing(server, [step](Workspace& workspace) { return umbriel::consumeNeighbor(workspace, step); });
  }

  bool swapInCycle(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return moving(server, [step](Workspace& workspace) { return umbriel::swapInCycle(workspace, step); });
  }

  bool swapTowards(Server& server, const Keybind& /*bind*/, std::string* /*error*/, wlr_direction direction) {
    return moving(server, [direction](Workspace& workspace) { return umbriel::swapTowards(workspace, direction); });
  }

  bool cycleWidth(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return resizing(server, [step](Workspace& workspace) { return umbriel::cycleWidth(workspace, step); });
  }

  bool cycleHeight(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    return resizing(server, [step](Workspace& workspace) { return umbriel::cycleHeight(workspace, step); });
  }

  bool setWidth(Server& server, const Keybind& bind, std::string* /*error*/) {
    return resizingBy(server, bind, &umbriel::setWidth);
  }

  bool setHeight(Server& server, const Keybind& bind, std::string* /*error*/) {
    return resizingBy(server, bind, &umbriel::setHeight);
  }

  bool modifyWidth(Server& server, const Keybind& bind, std::string* /*error*/) {
    return resizingBy(server, bind, &umbriel::modifyWidth);
  }

  bool modifyHeight(Server& server, const Keybind& bind, std::string* /*error*/) {
    return resizingBy(server, bind, &umbriel::modifyHeight);
  }

  bool resizeEdge(Server& server, const Keybind& bind, std::string* /*error*/, uint32_t edge) {
    const auto* arg = payloadIf<FractionArg>(bind);
    return arg == nullptr
        || resizing(server, [&](Workspace& workspace) { return umbriel::resizeEdge(workspace, edge, arg->fraction); });
  }

  bool moveSplit(Server& server, const Keybind& bind, std::string* /*error*/) {
    const auto* arg = payloadIf<WindowMoveSplitArg>(bind);
    return arg == nullptr || resizing(server, [arg](Workspace& workspace) {
             return umbriel::moveSplit(workspace, arg->deltaX, arg->deltaY);
           });
  }

  bool centerColumn(Server& server, const Keybind& /*bind*/, std::string* error) {
    Workspace* workspace = server.targets().workspace();
    if (workspace != nullptr && workspace->layoutMode() != LayoutMode::Scrolling) {
      return reject(error, "column-center requires the scrolling layout");
    }
    if (workspace != nullptr) {
      umbriel::centerColumn(*workspace);
    }
    return true;
  }

  bool toggleColumnTabbed(Server& server, const Keybind& /*bind*/, std::string* error) {
    return setTabbed(server, error, std::nullopt);
  }

  bool setColumnDisplay(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<ColumnDisplayArg>(bind);
    return arg == nullptr || setTabbed(server, error, arg->display == ColumnDisplay::Tabbed);
  }

  bool moveTab(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    if (Workspace* workspace = server.targets().workspace()) {
      umbriel::moveTab(*workspace, step);
    }
    return true;
  }

  bool toggleTabBar(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    return setBar(server, std::nullopt);
  }

  bool showTabBar(Server& server, const Keybind& /*bind*/, std::string* /*error*/, bool shown) {
    return setBar(server, shown);
  }

  bool changeMasterCount(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    if (Workspace* workspace = server.targets().workspace()) {
      umbriel::changeMasterCount(*workspace, step);
    }
    return true;
  }

  bool toggleSplit(Server& server, const Keybind& /*bind*/, std::string* error) {
    Workspace* workspace = server.targets().workspace();
    if (workspace != nullptr && workspace->layoutMode() != LayoutMode::Dwindle) {
      return reject(error, "layout-toggle-split requires the dwindle layout");
    }
    if (workspace != nullptr) {
      toggleDwindleSplit(*workspace);
    }
    return true;
  }

  bool setLayout(Server& server, const Keybind& bind, std::string* /*error*/) {
    Workspace* workspace = server.targets().pointerWorkspace();
    const auto* arg = payloadIf<LayoutModeArg>(bind);
    if (workspace == nullptr || arg == nullptr) {
      return true;
    }
    const LayoutMode mode = arg->mode ? *arg->mode : nextLayoutMode(arg->toggleSequence, workspace->layoutMode());
    if (mode != workspace->layoutMode()) {
      workspace->overrideLayoutMode(mode);
      // The layout behind an interactive tiled resize is gone.
      server.cursor()->grab().cancelStaleTiledResize();
    }
    return true;
  }

  bool arrangeWindows(Server& server, const Keybind& bind, std::string* error) {
    Workspace* workspace = server.targets().pointerWorkspace();
    if (workspace == nullptr) {
      return true;
    }
    if (workspace->layoutMode() != LayoutMode::Stacking) {
      return reject(error, "workspace-arrange requires the stacking layout");
    }
    const auto* arg = payloadIf<ArrangeLayoutArg>(bind);
    if (arg == nullptr || arg->mode == LayoutMode::Stacking) {
      return reject(error, "workspace-arrange requires scrolling, dwindle, or master");
    }
    // An empty workspace, or one whose windows are all minimized, pinned, attached, or fullscreen, is a no-op.
    wlr_box focusedTarget{};
    const bool placed = arrangeFloatingWithLayout(*workspace, server.pointerHold(), arg->mode, &focusedTarget);
    if (server.navigation().sceneChanged(placed)) {
      server.stateEvents().changed(StateEvent::Windows);
      // The box the focused window is heading for: its live box pairs the new origin with the size still presented at
      // the start of the resize animation, which can put the pointer over a neighbouring tile.
      server.navigation().pointerToBox(focusedTarget);
    }
    return true;
  }

  bool scrollLayout(Server& server, const Keybind& bind, std::string* /*error*/, int step) {
    Workspace* workspace = server.targets().pointerWorkspace();
    const bool underDrag = bind.wheel != WheelDirection::None && server.cursor()->grab().isDraggingIntoLayout();
    const double distance = step * config().layout.scrolling.scrollStep * (underDrag ? 2 : 1);
    if (workspace != nullptr && scrollStrip(*workspace, distance)) {
      server.navigation().stripScrolled(*workspace);
    }
    return true;
  }

} // namespace umbriel::actions
