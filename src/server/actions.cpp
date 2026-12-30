#include "server/actions.h"

#include "config/action_specs.h"
#include "config/config.h"
#include "config/keybind.h"
#include "config/resolve_outputs.h"
#include "core/output_identity.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "output/direction.h"
#include "output/output.h"
#include "output/output_zoom.h"
#include "overview/overview.h"
#include "scene/cheatsheet.h"
#include "scene/quit_confirm.h"
#include "server/keyboards.h"
#include "server/overlays.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

    // Forward declarations: the composite focus/move-or-output actions below
    // are defined earlier in the file than the plain output actions they fall
    // through to.
    bool focusOutput(Server& server, DesktopOutput& target);
    template <wlr_direction D> bool actionColumnMoveToOutput(Server& server, const Keybind& bind, std::string* error);
    void finishWorkspaceTransfer(Server& server, View& focused);

    std::optional<std::string_view> scratchpadName(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<ScratchpadArg>(bind);
      ScratchpadManager* manager = server.scratchpadManager();
      if (arg == nullptr || manager == nullptr) {
        if (error != nullptr) {
          *error = "scratchpad action carries no scratchpad selector";
        }
        return std::nullopt;
      }

      const std::string_view name = arg->name.empty() ? kImplicitScratchpad : std::string_view(arg->name);
      if (arg->name.empty() && !config().scratchpads.empty()) {
        if (error != nullptr) {
          *error = "scratchpad name required";
        }
        return std::nullopt;
      }
      if (!manager->hasScratchpad(name)) {
        if (error != nullptr) {
          *error = "unknown scratchpad: " + std::string(name);
        }
        return std::nullopt;
      }
      return name;
    }

    // The action was consumed, but with a message for the caller.
    bool reject(std::string* error, std::string message) {
      if (error != nullptr) {
        *error = std::move(message);
      }
      return true;
    }

    // Disjoint selector resolution: names resolve globally across the session; `--index` resolves 1-based on an output.
    // Pure by default; only callers that explicitly pass `allowMaterialize = true` materialize declared/`--create`
    // names.
    std::expected<Workspace*, std::string> resolveWorkspaceSelector(
        Server& server, const WorkspaceArg& selector, bool allowMaterialize = false, bool allowUnattached = false
    ) {
      DesktopOutput* preferred = server.desktopOutputs().preferred();
      WorkspaceGroup* group = preferred != nullptr ? server.workspaceInventory().groupOn(preferred) : nullptr;
      if (const auto* name = std::get_if<WorkspaceName>(&selector.reference)) {
        if (Workspace* existing = server.workspaceInventory().findByName(name->value)) {
          if (existing->attached() || allowUnattached) {
            return existing;
          }
          if (!allowMaterialize) {
            return std::unexpected("workspace is not attached to any output: " + name->value);
          }
          const auto plan = server.workspaceInventory().planCreation(name->value, selector.create, preferred);
          return plan ? server.workspaceInventory().materialize(*plan) : std::unexpected(plan.error());
        }
        if (!allowMaterialize) {
          return std::unexpected("unknown workspace: " + name->value);
        }
        const auto plan = server.workspaceInventory().planCreation(name->value, selector.create, preferred);
        return plan ? server.workspaceInventory().materialize(*plan) : std::unexpected(plan.error());
      }
      if (!selector.output.empty()) {
        DesktopOutput* output = server.desktopOutputs().named(selector.output);
        if (output == nullptr) {
          return std::unexpected("unknown output: " + selector.output);
        }
        group = server.workspaceInventory().groupOn(output);
        if (group == nullptr) {
          return std::unexpected("output has no workspace group: " + selector.output);
        }
      }
      const auto* index = std::get_if<WorkspaceIndex>(&selector.reference);
      if (index == nullptr) {
        return std::unexpected(std::string("action carries an invalid workspace selector"));
      }
      Workspace* target = index->value > 0 && group != nullptr ? group->workspaceAtClamped(index->value - 1) : nullptr;
      if (target == nullptr) {
        return std::unexpected(
            selector.output.empty()
                ? "unknown workspace position: " + std::to_string(index->value)
                : "unknown workspace on output " + selector.output + ": " + std::to_string(index->value)
        );
      }
      return target;
    }

    // The pointer-side fallback of windowActionWorkspace(): the scratchpad holding the seat (its focused window's, or
    // the empty one open on the pointer output), else the pointer output's active workspace. Wheel binds and explicit
    // workspace actions follow the pointer output.
    Workspace* pointerActionWorkspace(Server& server) {
      if (View* view = server.focus().scratchpadWindow()) {
        return view->workspace();
      }
      if (ScratchpadManager* scratchpad = server.scratchpadManager()) {
        if (const std::string_view name =
                scratchpad->activeOn(DesktopOutput::from(server.desktopOutputs().preferredWlr()));
            !name.empty() && server.focus().seatWindow() == nullptr) {
          return scratchpad->workspaceOf(name);
        }
      }
      return server.workspaceInventory().active();
    }

    // The workspace layout-relative window actions address: the keyboard-focused window's, so a keybind acts on the
    // window wearing the focus ring even when the pointer rests on another output. Else pointerActionWorkspace().
    Workspace* windowActionWorkspace(Server& server) {
      View* focused = server.focus().seatWindow();
      Workspace* workspace = focused != nullptr ? focused->workspace() : nullptr;
      if (workspace == nullptr) {
        return pointerActionWorkspace(server);
      }
      // Pinned windows can retain membership in an inactive workspace on their output.
      if (!workspace->scratchpad()) {
        return workspace->attached() ? workspace->group()->active() : pointerActionWorkspace(server);
      }
      return workspace;
    }

    // The output windowActionWorkspace() sits on, or null to let output lookups fall back to the pointer output.
    DesktopOutput* windowActionOutput(Server& server) {
      Workspace* workspace = windowActionWorkspace(server);
      return workspace != nullptr && !workspace->scratchpad() && workspace->attached() ? workspace->group()->output()
                                                                                       : nullptr;
    }

    Workspace* focusActionWorkspace(Server& server, const Keybind& bind) {
      return bind.wheel != WheelDirection::None ? pointerActionWorkspace(server) : windowActionWorkspace(server);
    }

    // Window IDs are ext-foreign-toplevel identifiers, the same strings
    // clients receive from the protocol and the IPC surface reuses.
    std::expected<View*, std::string> viewByForeignIdentifier(Server& server, std::string_view id) {
      for (const auto& view : server.views()) {
        if (!view->mapped()) {
          continue;
        }
        const char* identifier = view->extForeignIdentifier();
        if (identifier != nullptr && id == identifier) {
          return view.get();
        }
      }
      return std::unexpected("unknown window: " + std::string(id));
    }

    // The window id an action carries, or empty when it names none.
    std::string_view windowIdArg(const Keybind& bind) {
      const auto* arg = payloadIf<WindowIdArg>(bind);
      return arg != nullptr ? std::string_view(arg->id) : std::string_view{};
    }

    // Which focused window a window action addresses when it names none.
    enum class FocusSource : uint8_t {
      Seat,       // the keyboard focus, else the active workspace's focused window
      Scratchpad, // the keyboard focus while it is a scratchpad window, else none
      Workspace,  // the active workspace's focused window, whatever holds the keyboard
      Layout,     // the focused window of windowActionWorkspace(): the scratchpad's while one holds the keyboard
      Recent,     // the most recently focused mapped window on any active workspace
    };

    // The window whose place an action changes: the one `id` names, else the focused window `source` picks, which
    // may be null. An attached dialog's place is its parent's, so an action aimed at it acts on the window it lives
    // in. An `id` naming no mapped window is an error.
    std::expected<View*, std::string>
    placementTarget(Server& server, std::string_view id, FocusSource source = FocusSource::Seat) {
      const auto root = [](View* view) { return view != nullptr ? view->placementRoot() : nullptr; };
      if (!id.empty()) {
        return viewByForeignIdentifier(server, id).transform(root);
      }
      switch (source) {
      case FocusSource::Seat:
        return root(server.focus().window());
      case FocusSource::Scratchpad:
        return root(server.focus().scratchpadWindow());
      case FocusSource::Workspace: {
        if (server.focus().seatWindow() == nullptr && server.focus().scratchpadHoldsFocus()) {
          return nullptr;
        }
        Workspace* workspace = server.workspaceInventory().active();
        return workspace != nullptr ? workspace->focusedView() : nullptr;
      }
      case FocusSource::Layout: {
        Workspace* workspace = windowActionWorkspace(server);
        return workspace != nullptr ? workspace->focusedView() : nullptr;
      }
      case FocusSource::Recent:
        for (const auto& view : server.registry().placementRoots()) {
          if (view->mapped() && !view->minimized() && view->onActiveWorkspace()) {
            return view.get();
          }
        }
        return nullptr;
      }
      return nullptr;
    }

    // The window an action addresses itself, not its place: its client (close, kill, screencast) or its own effects.
    // The one `id` names, else the focused window that FocusSource::Seat picks, which may be null. An `id` naming no
    // mapped window is an error.
    std::expected<View*, std::string> clientTarget(Server& server, std::string_view id) {
      if (!id.empty()) {
        return viewByForeignIdentifier(server, id);
      }
      return server.focus().window();
    }

  } // namespace

  void moveViewToWorkspace(Server& server, View& view, Workspace& target, bool follow) {
    Workspace* source = view.workspace();
    const bool workspaceChanged = source != &target;
    ScratchpadManager* scratchpad = server.scratchpadManager();
    const bool fromScratchpad = scratchpad != nullptr && scratchpad->contains(&view);
    DesktopOutput* sourceOutput = fromScratchpad          ? scratchpad->outputFor(&view)
        : source != nullptr && source->group() != nullptr ? source->group()->output()
                                                          : nullptr;
    if (fromScratchpad && !scratchpad->restoreToWorkspace(&view, &target)) {
      return;
    }
    const bool floating = view.floating();
    std::optional<double> widthFrac;
    bool fullWidth = false;
    if (!floating && target.scrollingLayout() != nullptr) {
      const ScrollingLayout* sourceLayout = source != nullptr ? source->scrollingLayout() : nullptr;
      if (sourceLayout != nullptr) {
        const int column = sourceLayout->columnOf(&view);
        const auto& columns = sourceLayout->columns();
        if (column >= 0 && column < static_cast<int>(columns.size())) {
          const Column& sourceColumn = columns[static_cast<size_t>(column)];
          widthFrac = sourceColumn.savedWidthFrac > 0.0 ? sourceColumn.savedWidthFrac : sourceColumn.widthFrac;
          fullWidth = sourceLayout->isFullWidth(column);
        }
      }
    }
    if (floating) {
      view.rememberFloatingPosition();
    }
    if (!fromScratchpad) {
      view.moveToWorkspace(&target, true, LayoutAttachOrigin::MovedView); // layoutAttach self-guards on tiled()
    }
    if (workspaceChanged && !view.tiled()) {
      // layoutAttach only handles tiled arrivals.
      target.exitFullscreenForIncomingView(&view);
    }
    if (widthFrac.has_value()) {
      ScrollingLayout* targetLayout = target.scrollingLayout();
      const int column = targetLayout != nullptr ? targetLayout->columnOf(&view) : -1;
      if (column >= 0) {
        targetLayout->setWidthFraction(column, *widthFrac);
        if (fullWidth && !targetLayout->isFullWidth(column)) {
          targetLayout->toggleFullWidth(column);
        }
        target.markArrange(true);
      }
    }
    if (!follow) {
      if (floating) {
        view.restoreFloatingPosition();
      }
      // Detaching the view already handed the source workspace's focus to a replacement, so the seat only follows
      // that replacement; a source left empty clears the keyboard focus, the way an empty workspace does elsewhere.
      // The cursor deliberately stays put: nothing travelled with the window.
      if (workspaceChanged) {
        server.focus().refocus(sourceOutput);
      }
      return;
    }
    target.group()->activate(&target);
    if (floating) {
      view.restoreFloatingPosition();
    }
    server.focus().focusView(&view, FocusReason::Directional);
    if (fromScratchpad) {
      scratchpad->finishRestoreTransition(view);
    }
    if (workspaceChanged) {
      finishWorkspaceTransfer(server, view);
    }
  }

  namespace {

    void rebuildTransferredColumn(Workspace& target, const Column& column, int targetIndex) {
      if (column.views.empty()) {
        return;
      }
      if (target.layoutMode() == LayoutMode::Stacking) {
        for (View* view : column.views) {
          view->moveToWorkspace(&target);
        }
        return;
      }
      View* first = column.views.front();
      first->moveToWorkspace(&target, /*attachToLayout=*/false);
      target.layout().insertView(first, targetIndex);
      View* insertionAnchor = first;
      for (size_t row = 1; row < column.views.size(); ++row) {
        View* view = column.views[row];
        view->moveToWorkspace(&target, /*attachToLayout=*/false);
        target.layout().insertViewIntoColumn(view, target.layout().columnOf(insertionAnchor), static_cast<int>(row));
        if (target.layout().columnOf(view) != target.layout().columnOf(first)) {
          // Splitting layouts flatten a source stack. Advance the insertion
          // anchor so three or more members retain their original order.
          insertionAnchor = view;
        }
      }

      if (ScrollingLayout* scrolling = target.scrollingLayout()) {
        const int targetColumn = scrolling->columnOf(first);
        const double normalWidth = column.savedWidthFrac > 0.0 ? column.savedWidthFrac : column.widthFrac;
        scrolling->setWidthFraction(targetColumn, normalWidth);
        if (column.savedWidthFrac > 0.0) {
          scrolling->toggleFullWidth(targetColumn);
        }
        scrolling->adoptTabs(targetColumn, column.tabs);
        for (size_t row = 0; row < column.heightWeights.size(); row = column.tabs.unitEnd(row)) {
          scrolling->setHeightWeight(targetColumn, static_cast<int>(row), column.heightWeights[row]);
        }
        scrolling->setTopGapWeight(targetColumn, column.topGapWeight);
        scrolling->setBottomGapWeight(targetColumn, column.bottomGapWeight);
      } else if (TabbedContainers* tabs = target.layout().tabbedContainers()) {
        const int targetColumn = target.layout().columnOf(first);
        const auto& targetColumns = target.layout().columns();
        if (targetColumn < 0
            || targetColumn >= static_cast<int>(targetColumns.size())
            || targetColumns[static_cast<size_t>(targetColumn)].views != column.views) {
          // A group merged with existing area rows cannot keep its own display.
          return;
        }
        // A master area can show one group spanning all its rows, not separate
        // groups and standalone rows. Its new-area default cannot change the source display.
        const auto& groups = column.tabs.groups();
        const bool wholeGroup =
            groups.size() == 1 && groups.front().first == 0 && groups.front().count == column.views.size();
        tabs->setTabbed(first, wholeGroup);
        if (wholeGroup) {
          const TabGroup& group = groups.front();
          tabs->selectTab(column.views[group.active]);
          if (group.bar.has_value()) {
            tabs->setTabBar(first, group.bar);
          }
        }
      }
    }

    // Move the column of the window FocusSource::Layout picks to `target` as one structural unit. Rebuild it only
    // after snapshotting because every view transfer mutates the source layout. A floating window has no column, so
    // it follows the single-window behavior used by the directional output actions.
    void moveFocusedColumnToWorkspace(
        Server& server, Workspace& target, std::optional<wlr_direction> direction = std::nullopt
    ) {
      Workspace* source = windowActionWorkspace(server);
      View* focused = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr);
      if (source == nullptr || source == &target || focused == nullptr) {
        return;
      }
      const int columnIndex = source->layout().columnOf(focused);
      const auto& sourceColumns = source->layout().columns();
      if (columnIndex < 0 || columnIndex >= static_cast<int>(sourceColumns.size())) {
        moveViewToWorkspace(server, *focused, target);
        return;
      }

      const Column column = sourceColumns[static_cast<size_t>(columnIndex)];
      if (column.views.empty()) {
        return;
      }
      // The column leaves its scratchpad as a unit; dropping membership first lets the rebuild move each window.
      if (source->scratchpad()) {
        for (View* view : column.views) {
          server.scratchpadManager()->remove(view);
        }
      }

      target.exitFullscreenForIncomingView(focused);

      const int focusedTargetColumn = target.layout().columnOf(target.focusedView());
      int targetIndex =
          focusedTargetColumn >= 0 ? focusedTargetColumn + 1 : static_cast<int>(target.layout().columns().size());
      if (direction && target.scrollingLayout() != nullptr) {
        const bool vertical = target.scrollingVertical();
        if (*direction == (vertical ? WLR_DIRECTION_DOWN : WLR_DIRECTION_RIGHT)) {
          targetIndex = 0;
        } else if (*direction == (vertical ? WLR_DIRECTION_UP : WLR_DIRECTION_LEFT)) {
          targetIndex = static_cast<int>(target.layout().columns().size());
        }
      }
      rebuildTransferredColumn(target, column, targetIndex);

      target.markArrange();
      target.group()->activate(&target);
      server.focus().focusView(focused, FocusReason::Directional);
      finishWorkspaceTransfer(server, *focused);
    }

    // Adjacent to `reference`, or the pointer output when unspecified. No wrap-around.
    DesktopOutput*
    adjacentOutput(Server& server, wlr_direction direction, std::string* error, DesktopOutput* reference = nullptr) {
      if (reference == nullptr) {
        reference = server.desktopOutputs().preferred();
      }
      if (reference == nullptr) {
        if (error != nullptr) {
          *error = "no outputs";
        }
        return nullptr;
      }

      OutputDirection outputDirection;
      switch (direction) {
      case WLR_DIRECTION_LEFT:
        outputDirection = OutputDirection::Left;
        break;
      case WLR_DIRECTION_RIGHT:
        outputDirection = OutputDirection::Right;
        break;
      case WLR_DIRECTION_UP:
        outputDirection = OutputDirection::Up;
        break;
      case WLR_DIRECTION_DOWN:
        outputDirection = OutputDirection::Down;
        break;
      default:
        if (error != nullptr) {
          *error = "no output in that direction";
        }
        return nullptr;
      }

      std::vector<DesktopOutput*> outputs;
      std::vector<OutputBox> boxes;
      size_t referenceIndex = 0;
      bool foundReference = false;
      for (const auto& output : server.outputs().all()) {
        wlr_box box{};
        wlr_output_layout_get_box(server.desktopOutputs().layout(), output->wlr(), &box);
        if (box.width <= 0 || box.height <= 0) {
          continue;
        }
        if (output.get() == reference) {
          referenceIndex = boxes.size();
          foundReference = true;
        }
        outputs.push_back(output.get());
        boxes.push_back({box.x, box.y, box.width, box.height});
      }

      double refX = server.cursor()->wlr()->x;
      double refY = server.cursor()->wlr()->y;
      if (foundReference && reference != server.desktopOutputs().preferred()) {
        const OutputBox& box = boxes[referenceIndex];
        refX = box.x + box.width / 2.0;
        refY = box.y + box.height / 2.0;
      }
      const std::optional<size_t> adjacent =
          foundReference ? adjacentOutputIndex(boxes, referenceIndex, outputDirection, refX, refY) : std::nullopt;
      if (!adjacent) {
        if (error != nullptr) {
          const char* name = nullptr;
          switch (direction) {
          case WLR_DIRECTION_LEFT:
            name = "left";
            break;
          case WLR_DIRECTION_RIGHT:
            name = "right";
            break;
          case WLR_DIRECTION_UP:
            name = "above";
            break;
          case WLR_DIRECTION_DOWN:
            name = "below";
            break;
          default:
            name = "that direction";
            break;
          }
          *error = std::string("no output to the ") + name;
        }
        return nullptr;
      }
      return outputs[*adjacent];
    }

    bool focusAdjacentOutput(Server& server, Workspace* workspace, wlr_direction direction, std::string* error) {
      DesktopOutput* reference = workspace != nullptr && !workspace->scratchpad() && workspace->attached()
          ? workspace->group()->output()
          : nullptr;
      std::string message;
      DesktopOutput* target = adjacentOutput(server, direction, &message, reference);
      return target != nullptr ? focusOutput(server, *target) : reject(error, std::move(message));
    }

    // The output `step` places away from `reference` (the pointer output when unspecified) in layout order, wrapping at
    // both ends. Null with a message when this session has only one output.
    DesktopOutput* cycledOutput(Server& server, int step, std::string* error, DesktopOutput* reference = nullptr) {
      if (reference == nullptr) {
        reference = server.desktopOutputs().preferred();
      }
      if (reference == nullptr) {
        if (error != nullptr) {
          *error = "no outputs";
        }
        return nullptr;
      }

      std::vector<DesktopOutput*> outputs;
      std::vector<OutputBox> boxes;
      size_t referenceIndex = 0;
      bool foundReference = false;
      for (const auto& output : server.outputs().all()) {
        wlr_box box{};
        wlr_output_layout_get_box(server.desktopOutputs().layout(), output->wlr(), &box);
        if (box.width <= 0 || box.height <= 0) {
          continue;
        }
        if (output.get() == reference) {
          referenceIndex = boxes.size();
          foundReference = true;
        }
        outputs.push_back(output.get());
        boxes.push_back({box.x, box.y, box.width, box.height});
      }

      const std::optional<size_t> next = foundReference ? cyclicOutputIndex(boxes, referenceIndex, step) : std::nullopt;
      if (!next) {
        if (error != nullptr) {
          *error = "no other output";
        }
        return nullptr;
      }
      return outputs[*next];
    }

    // Warp the cursor to the center of `output`'s usable area so subsequent
    // actions resolve against the target monitor (focus is cursor-defined).
    void warpToOutputCenter(Server& server, DesktopOutput& output) {
      const wlr_box usable = output.usableArea();
      server.cursor()->warpToPreservingFocus(usable.x + usable.width / 2.0, usable.y + usable.height / 2.0);
    }

    // Session
    bool actionScreenshot(Server& server, const Keybind& bind, std::string* error) {
      return server.screenshots().take(bind, error);
    }

    bool actionSpawn(Server& server, const Keybind& bind, std::string* /*error*/) {
      const auto* arg = payloadIf<SpawnArg>(bind);
      server.launcher().spawn({
          .command = arg != nullptr ? arg->command.c_str() : "",
          .activationToken = true,
          .floating = bind.action == KeybindAction::SpawnFloating,
      });
      return true;
    }

    bool actionSessionLock(Server& server, const Keybind& /*bind*/, std::string* error) {
      return server.lock().request(error);
    }

    bool actionSessionQuit(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<QuitArg>(bind);
      const bool skip = arg != nullptr && arg->skipConfirmation;
      QuitConfirm* confirm = server.overlays().confirmation();
      // While locked the dialog would be hidden behind the lock surface, so quit
      // directly; the lock client's own UI is the confirmation there.
      if (!skip && !server.sessionState().hidden() && confirm != nullptr) {
        if (!confirm->visible()) {
          server.permissions().confirmSessionQuit();
          return true;
        }
        if (confirm->kind() != QuitConfirm::Kind::SessionQuit) {
          return reject(error, "another confirmation is active");
        }
      }
      server.runtime().requestExit();
      return true;
    }

    bool actionConfigReload(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      const ConfigReloadResult result = reloadConfig();
      server.handleConfigReload(result);
      return true;
    }

    bool actionCursorHide(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      server.cursor()->hideCursor();
      return true;
    }

    bool actionCursorShow(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      server.cursor()->noteActivity();
      return true;
    }

    // Direction > 0 zooms in, < 0 out, 0 resets; on the output under the pointer.
    template <int Direction> bool actionZoom(Server& server, const Keybind& /*bind*/, std::string* error) {
      const wlr_cursor* cursor = server.cursor()->wlr();
      const wlr_output* under = wlr_output_layout_output_at(server.desktopOutputs().layout(), cursor->x, cursor->y);
      if (under == nullptr) {
        return reject(error, "no output under the pointer");
      }
      OutputZoom& zoom = Output::from(DesktopOutput::from(under))->zoom();
      if constexpr (Direction == 0) {
        zoom.reset();
      } else {
        zoom.step(Direction, cursor->x, cursor->y);
      }
      return true;
    }

    template <bool Powered> bool actionDpms(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<OutputArg>(bind);
      const std::string requested = arg != nullptr ? arg->output : std::string{};
      bool found = false;
      bool changed = false;
      for (const auto& output : server.outputs().all()) {
        const char* name = output->wlr()->name;
        if (!requested.empty() && outputNameMatch(output->identity(), requested) == OutputNameMatch::None) {
          continue;
        }
        found = true;
        if (!output->desktopEnabled()) {
          if (!requested.empty()) {
            return reject(error, "output is disabled: " + requested);
          }
          continue;
        }
        if (!output->setPowered(Powered)) {
          return reject(error, "failed to change output power: " + std::string(name != nullptr ? name : "unknown"));
        }
        changed = true;
      }
      if (!found) {
        return reject(error, "unknown output: " + requested);
      }
      if (!changed) {
        return reject(error, "no enabled outputs");
      }
      return true;
    }

    std::expected<DesktopOutput*, std::string> resolveOutputSelector(Server& server, const std::string& requested) {
      DesktopOutput* target = nullptr;
      OutputNameMatch targetMatch = OutputNameMatch::None;
      for (const auto& output : server.outputs().all()) {
        const OutputNameMatch match = outputNameMatch(output->identity(), requested);
        if (match == OutputNameMatch::None) {
          continue;
        }
        if (match == OutputNameMatch::Connector) {
          target = output.get();
          targetMatch = match;
          break;
        }
        if (target != nullptr && targetMatch == OutputNameMatch::Descriptor) {
          return std::unexpected("output descriptor is ambiguous: " + requested);
        }
        target = output.get();
        targetMatch = match;
      }
      if (target == nullptr) {
        return std::unexpected("unknown output: " + requested);
      }

      return target;
    }

    enum class OutputEnableAction {
      Disable,
      Enable,
      Toggle,
    };

    template <OutputEnableAction Action>
    bool actionOutputEnablement(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<OutputArg>(bind);
      if (arg == nullptr || arg->output.empty()) {
        return reject(error, "output name is required");
      }

      const auto resolved = resolveOutputSelector(server, arg->output);
      if (!resolved) {
        return reject(error, resolved.error());
      }
      DesktopOutput* target = *resolved;

      bool enabled = Action == OutputEnableAction::Enable;
      if constexpr (Action == OutputEnableAction::Toggle) {
        enabled = !target->desktopEnabled();
      }
      if (!server.outputs().setEnabled(*Output::from(target), enabled)) {
        return reject(error, "failed to change logical output state: " + arg->output);
      }
      return true;
    }

    bool actionOutputSdrWhite(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<SdrWhiteArg>(bind);
      if (arg == nullptr) {
        return reject(error, "action carries no sdr white level");
      }

      DesktopOutput* output = nullptr;
      if (arg->output.empty()) {
        output = server.desktopOutputs().preferred();
      } else {
        for (const auto& candidate : server.outputs().all()) {
          if (outputNameMatch(candidate->identity(), arg->output) != OutputNameMatch::None) {
            output = candidate.get();
            break;
          }
        }
      }
      if (output == nullptr) {
        return reject(error, arg->output.empty() ? "no focused output" : "unknown output: " + arg->output);
      }
      Output::from(output)->setRuntimeSdrWhite(static_cast<float>(arg->nits));
      return true;
    }

    bool actionKeyboardLayoutNext(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      return server.keyboards().cycleLayout();
    }

    bool actionKeyboardLayoutSet(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<IndexArg>(bind);
      if (arg == nullptr) {
        return reject(error, "keyboard layout index is required");
      }
      if (!server.keyboards().setLayoutByIndex(arg->index)) {
        return reject(error, "no keyboard layout at index " + std::to_string(arg->index));
      }
      return true;
    }

    bool actionShortcutsInhibitToggle(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (server.shortcutsInhibitors().toggle()) {
        return true;
      }
      return reject(error, "keyboard shortcuts inhibition requires an unlocked focused surface");
    }

    bool actionSubmap(Server& server, const Keybind& bind, std::string* /*error*/) {
      const auto* arg = payloadIf<SubmapArg>(bind);
      if (arg == nullptr) {
        return false;
      }
      if (isSubmapReset(*arg)) {
        if (!server.bindings().inSubmap()) {
          return false;
        }
        server.bindings().popSubmap();
      } else {
        server.bindings().pushSubmap(arg->name);
      }
      return true;
    }

    bool actionScreenCastClear(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      server.permissions().clearScreenCastTarget();
      return true;
    }

    bool actionScreenCastSetWindow(Server& server, const Keybind& bind, std::string* error) {
      const auto target = clientTarget(server, windowIdArg(bind));
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      View* view = *target;
      if (view == nullptr) {
        return reject(error, "no focused window");
      }
      if (view->extForeignIdentifier() == nullptr) {
        return reject(error, "window has no capture identifier");
      }
      return server.permissions().setScreenCastWindow(*view, error);
    }

    bool actionScreenCastSetOutput(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<OutputArg>(bind);
      DesktopOutput* output = arg != nullptr && !arg->output.empty() ? server.desktopOutputs().named(arg->output)
                                                                     : server.desktopOutputs().preferred();
      if (output == nullptr) {
        return reject(
            error, arg != nullptr && !arg->output.empty() ? "unknown output: " + arg->output : "no focused output"
        );
      }
      return server.permissions().setScreenCastOutput(*Output::from(output), error);
    }

    bool actionScreenCastFollowWindow(Server& server, const Keybind& /*bind*/, std::string* error) {
      return server.permissions().followScreenCastWindow(error);
    }

    bool actionScreenCastFollowOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
      return server.permissions().followScreenCastOutput(error);
    }

    bool actionScreenCastFollowStop(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      server.permissions().stopFollowingScreenCast();
      return true;
    }

    bool warpCursorToWindow(Server& server, View& view) { return server.cursor()->warpToView(view); }

    bool maybeWarpCursorToWindow(Server& server, View* view) {
      Overview* overview = server.overview();
      if (config().input.cursor.followsFocus && view != nullptr && (overview == nullptr || !overview->active())) {
        return warpCursorToWindow(server, *view);
      }
      return false;
    }

    void finishWorkspaceTransfer(Server& server, View& focused) {
      if (maybeWarpCursorToWindow(server, &focused)) {
        return;
      }
      DesktopOutput* destination = focused.currentOutput();
      if (destination != nullptr && destination != server.desktopOutputs().preferred()) {
        warpToOutputCenter(server, *destination);
      }
    }

    void focusWindowFromNavigation(Server& server, View* view) {
      if (view == nullptr) {
        return;
      }
      // A focus binding reaching a tile under a fullscreen tile shows it.
      if (Workspace* workspace = view->workspace()) {
        workspace->endFullscreenOver(*view);
      }
      server.focus().focusView(view, FocusReason::Directional);
      maybeWarpCursorToWindow(server, view);
    }

    // The focused window as an action is about to move it, with where it rests, to tell whether the action moved it.
    struct FocusedMove {
      View* view = nullptr;
      wlr_box target{};
    };

    FocusedMove beginFocusedMove(Server& server) {
      View* focused = server.focus().seatWindow();
      if ((!config().input.cursor.followsFocus && !config().input.focus.followsMouseEnabled()) || focused == nullptr) {
        return {};
      }
      View* view = focused->placementRoot();
      if (!view->mapped()) {
        return {};
      }
      return {.view = view, .target = server.cursor()->viewTargetBox(*view)};
    }

    // A moved window leaves another window under a stationary pointer unless the cursor follows it.
    void finishFocusedMove(Server& server, const FocusedMove& move) {
      if (move.view == nullptr || !move.view->mapped()) {
        return;
      }
      const View* focused = server.focus().seatWindow();
      if (focused == nullptr || focused->placementRoot() != move.view) {
        return;
      }
      const wlr_box target = server.cursor()->viewTargetBox(*move.view);
      if (wlr_box_equal(&target, &move.target)) {
        return;
      }
      if (config().input.focus.followsMouseEnabled()) {
        server.cursor()->invalidateHoverFocus();
        server.cursor()->refocusAfterSceneChange();
      }
      maybeWarpCursorToWindow(server, move.view);
    }

    bool actionWindowClose(Server& server, const Keybind& bind, std::string* error) {
      const auto target = clientTarget(server, windowIdArg(bind));
      if (!target.has_value()) {
        if (error != nullptr) {
          *error = target.error();
        }
        return false;
      }
      if (View* view = *target) {
        view->requestClose();
      }
      return true;
    }

    bool actionWindowSetOpacity(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<WindowOpacitySetArg>(bind);
      if (arg == nullptr) {
        return reject(error, "action carries no opacity argument");
      }
      const auto target = clientTarget(server, arg->id);
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      View* view = *target;
      if (view == nullptr) {
        return reject(error, "no focused window");
      }
      if (arg->opacity.has_value()) {
        view->setOpacityOverride(*arg->opacity);
      } else {
        view->clearOpacityOverride();
      }
      return true;
    }

    bool actionWindowModifyOpacity(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<WindowOpacityModifyArg>(bind);
      if (arg == nullptr) {
        return reject(error, "action carries no opacity delta");
      }
      const auto target = clientTarget(server, arg->id);
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      View* view = *target;
      if (view == nullptr) {
        return reject(error, "no focused window");
      }
      view->modifyOpacityOverride(arg->delta);
      return true;
    }

    bool actionWindowKill(Server& server, const Keybind& bind, std::string* error) {
      const auto target = clientTarget(server, windowIdArg(bind));
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      View* view = *target;
      if (view == nullptr) {
        return true;
      }
      if (auto result = view->killClient(); !result) {
        return reject(error, std::move(result.error()));
      }
      return true;
    }

    bool actionWindowMinimize(Server& server, const Keybind& bind, std::string* error) {
      const auto target = placementTarget(server, windowIdArg(bind));
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      View* view = *target;
      if (view == nullptr || view->minimized()) {
        return true;
      }
      if (!view->minimizable()) {
        return reject(error, "window-minimize needs a floating, unpinned window on a workspace");
      }
      if (!view->requestMinimize()) {
        return reject(error, "window-minimize cannot hide a fullscreen window or one being moved or resized");
      }
      return true;
    }

    bool actionWindowRestoreMinimized(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      Workspace* workspace = server.workspaceInventory().active();
      if (workspace == nullptr) {
        return true;
      }
      View* latest = nullptr;
      for (View* view : workspace->allViews()) {
        if (view->mapped()
            && view->minimized()
            && (latest == nullptr || view->minimizeSerial() > latest->minimizeSerial())) {
          latest = view;
        }
      }
      if (latest != nullptr) {
        server.focus().focusView(latest, FocusReason::ForeignActivation);
        maybeWarpCursorToWindow(server, latest);
      }
      return true;
    }

    bool actionWorkspaceToggleShowDesktop(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = server.workspaceInventory().active()) {
        workspace->toggleShowDesktop();
      }
      return true;
    }

    bool tiledDragActive(Server& server) {
      const Cursor* cursor = server.cursor();
      return cursor != nullptr && cursor->grab().isDraggingIntoLayout();
    }

    void invalidateHoverFocusAfterSceneChange(Server& server, bool changed) {
      if (changed && config().input.focus.followsMouseEnabled()) {
        server.cursor()->invalidateHoverFocus();
        server.cursor()->refocusAfterSceneChange();
      }
    }

    template <int Sign> void scrollActiveLayout(Server& server, int multiplier = 1) {
      Workspace* workspace = pointerActionWorkspace(server);
      ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
      if (scrolling == nullptr || !workspace->attached() || workspace->group()->output() == nullptr) {
        return;
      }
      const auto step = static_cast<double>(config().layout.scrolling.scrollStep * multiplier);
      const int viewportPrimary = workspace->scrollViewportExtent();
      const auto maxScroll = static_cast<double>(scrolling->maxScroll(viewportPrimary));
      const double oldScroll = scrolling->scroll();
      const double newScroll = std::clamp(oldScroll + Sign * step, 0.0, maxScroll);
      if (newScroll == oldScroll) {
        return;
      }
      scrolling->setScroll(newScroll);
      workspace->markArrange();
      if (config().input.focus.followsMouseEnabled()) {
        workspace->deferScrollHoverFocus();
        server.cursor()->refocusAfterSceneChange();
      }
    }

    bool actionPointerDrag(Server& /*server*/, const Keybind& bind, std::string* error) {
      if (bind.mouseButton == 0) {
        if (error != nullptr) {
          *error = "a drag action requires a mouse-button binding";
        }
        return false;
      }
      // Cursor owns the motion and release portion of this press-triggered action.
      return true;
    }

    template <int Direction> bool actionFocusAdjacent(Server& server, const Keybind& bind, std::string* error) {
      if (bind.wheel != WheelDirection::None && tiledDragActive(server)) {
        scrollActiveLayout<Direction>(server, 2);
        return true;
      }
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        if (View* target = workspace->focusAdjacent(Direction)) {
          focusWindowFromNavigation(server, target);
          return true;
        }
        return reject(error, "no focusable window in that direction");
      }
      return reject(error, "no active workspace");
    }

    template <int Direction, wlr_direction WlrDir>
    bool actionFocusHorizontalOrOutput(Server& server, const Keybind& bind, std::string* error) {
      Workspace* workspace = focusActionWorkspace(server, bind);
      if (workspace != nullptr) {
        if (View* target = workspace->focusAdjacent(Direction)) {
          focusWindowFromNavigation(server, target);
          return true;
        }
      }
      return focusAdjacentOutput(server, workspace, WlrDir, error);
    }

    template <int Direction, wlr_direction WlrDir>
    bool actionFocusVerticalOrOutput(Server& server, const Keybind& bind, std::string* error) {
      Workspace* workspace = focusActionWorkspace(server, bind);
      if (workspace != nullptr) {
        if (View* target = workspace->focusVertical(Direction)) {
          focusWindowFromNavigation(server, target);
          return true;
        }
      }
      return focusAdjacentOutput(server, workspace, WlrDir, error);
    }

    // Tab or untab the focused column; nullopt toggles. A layout whose columns cannot be tabbed refuses.
    bool setFocusedColumnTabbed(Server& server, std::optional<bool> tabbed, std::string* error) {
      Workspace* workspace = windowActionWorkspace(server);
      if (workspace == nullptr) {
        return true;
      }
      if (workspace->layout().tabbedContainers() == nullptr) {
        return reject(error, "tabs need a layout with columns: scrolling or master");
      }
      workspace->setFocusedColumnTabbed(tabbed);
      return true;
    }

    bool actionColumnToggleTabbed(Server& server, const Keybind& /*bind*/, std::string* error) {
      return setFocusedColumnTabbed(server, std::nullopt, error);
    }

    bool actionColumnSetDisplay(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<ColumnDisplayArg>(bind);
      if (arg == nullptr) {
        return true;
      }
      return setFocusedColumnTabbed(server, arg->display == ColumnDisplay::Tabbed, error);
    }

    template <int Direction>
    bool actionColumnFocusTabStep(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        focusWindowFromNavigation(server, workspace->tabs().stepTarget(Direction));
      }
      return true;
    }

    bool actionColumnFocusTab(Server& server, const Keybind& bind, std::string* /*error*/) {
      const auto* arg = payloadIf<IndexArg>(bind);
      Workspace* workspace = focusActionWorkspace(server, bind);
      if (arg != nullptr && workspace != nullptr) {
        focusWindowFromNavigation(server, workspace->tabs().indexTarget(arg->index));
      }
      return true;
    }

    template <int Direction> bool actionColumnMoveTab(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->moveFocusedTab(Direction);
      }
      return true;
    }

    // Draw (1) or hide (0) the focused tab group's bar, or toggle it (-1).
    template <int Shown> bool actionColumnTabBar(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->setFocusedTabBar(Shown < 0 ? std::nullopt : std::optional<bool>(Shown > 0));
      }
      return true;
    }

    template <int Direction> bool actionFocusVertical(Server& server, const Keybind& bind, std::string* error) {
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        if (View* target = workspace->focusVertical(Direction)) {
          focusWindowFromNavigation(server, target);
          return true;
        }
        return reject(error, "no focusable window in that direction");
      }
      return reject(error, "no active workspace");
    }

    template <int Direction>
    bool actionFocusVerticalOrWorkspace(Server& server, const Keybind& bind, std::string* /*error*/) {
      Workspace* workspace = focusActionWorkspace(server, bind);
      if (workspace != nullptr) {
        if (View* target = workspace->focusVertical(Direction)) {
          focusWindowFromNavigation(server, target);
          return true;
        }
      }
      // No layout window in this direction. A detached scratchpad has no
      // layout neighbor, so retain the composite action's workspace fallback.
      if (workspace == nullptr || workspace->scratchpad()) {
        workspace = server.workspaceInventory().active();
      }
      WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
      if (group == nullptr) {
        return true;
      }
      const size_t index = workspace->index();
      if (Direction < 0 && index == 0) {
        return true;
      }
      Workspace* targetWorkspace = group->workspaceAt(index + static_cast<size_t>(Direction));
      if (targetWorkspace != nullptr && targetWorkspace != group->active()) {
        group->select(targetWorkspace);
        Workspace* selected = group->active();
        maybeWarpCursorToWindow(server, selected != nullptr ? selected->focusedView() : nullptr);
      }
      return true;
    }

    template <int Direction> bool actionMoveColumn(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        invalidateHoverFocusAfterSceneChange(server, workspace->moveFocusedColumn(Direction));
        finishFocusedMove(server, move);
      }
      return true;
    }

    template <int Direction>
    bool actionMoveHorizontal(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        invalidateHoverFocusAfterSceneChange(server, workspace->moveFocusedHorizontal(Direction));
        finishFocusedMove(server, move);
      }
      return true;
    }

    bool actionFocusFirstColumn(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        if (View* target = workspace->focusFirstColumn()) {
          focusWindowFromNavigation(server, target);
        }
      }
      return true;
    }

    bool actionFocusLastColumn(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        if (View* target = workspace->focusLastColumn()) {
          focusWindowFromNavigation(server, target);
        }
      }
      return true;
    }

    bool actionMoveColumnFirst(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        workspace->moveFocusedColumnFirst();
        finishFocusedMove(server, move);
      }
      return true;
    }

    bool actionMoveColumnLast(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        workspace->moveFocusedColumnLast();
        finishFocusedMove(server, move);
      }
      return true;
    }

    template <int Direction, wlr_direction WlrDir>
    bool actionMoveHorizontalOrOutput(Server& server, const Keybind& bind, std::string* error) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        const View* focused = workspace->focusedView();
        const bool moved = focused != nullptr && focused->floating() ? workspace->moveFocusedHorizontal(Direction)
                                                                     : workspace->moveFocusedColumn(Direction);
        if (moved) {
          finishFocusedMove(server, move);
          return true;
        }
      }
      // A scratchpad roams between outputs as a unit, so its windows have no output fallback.
      if (server.focus().scratchpadHoldsFocus()) {
        return true;
      }
      return actionColumnMoveToOutput<WlrDir>(server, bind, error);
    }

    template <int Direction, wlr_direction WlrDir>
    bool actionMoveVerticalOrOutput(Server& server, const Keybind& bind, std::string* error) {
      const FocusedMove move = beginFocusedMove(server);
      if (Workspace* workspace = windowActionWorkspace(server);
          workspace != nullptr && workspace->moveFocusedVertical(Direction)) {
        finishFocusedMove(server, move);
        return true;
      }
      if (server.focus().scratchpadHoldsFocus()) {
        return true;
      }
      return actionColumnMoveToOutput<WlrDir>(server, bind, error);
    }

    template <int Direction> bool actionMoveVertical(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        workspace->moveFocusedVertical(Direction);
        finishFocusedMove(server, move);
      }
      return true;
    }

    // The workspace one step from `index`, wrapping around the ends of the
    // inventory when the output enables cyclic workspaces. Null means the step
    // leaves the inventory, or that the output owns no workspace at all. Every adjacent switch and move resolves its
    // target here so they cannot disagree at the ends; the rule is read per call, so a reload applies at once.
    Workspace* stepWorkspace(WorkspaceGroup& group, size_t index, int step) {
      const size_t count = group.workspaceCount();
      if (count == 0) {
        return nullptr;
      }
      const long long target = static_cast<long long>(index) + step;
      if (target >= 0 && target < static_cast<long long>(count)) {
        return group.workspaceAt(static_cast<size_t>(target));
      }
      const DesktopOutput* output = group.output();
      const OutputRule* rule = output != nullptr ? findOutputRule(config(), output->identity()) : nullptr;
      if (rule == nullptr || !rule->cyclicWorkspaces) {
        return nullptr;
      }
      return step < 0 ? group.workspaceAt(count - 1) : group.workspaceAt(0);
    }

    // A scratchpad has no place in its output's inventory; steps start from the workspace it covers.
    Workspace* inventoryWorkspace(Workspace& workspace) {
      return workspace.scratchpad() && workspace.group() != nullptr ? workspace.group()->active() : &workspace;
    }

    template <int Direction>
    bool actionMoveVerticalOrWorkspace(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      const FocusedMove move = beginFocusedMove(server);
      Workspace* source = windowActionWorkspace(server);
      if (source != nullptr && source->moveFocusedVertical(Direction)) {
        finishFocusedMove(server, move);
      } else if (source != nullptr) {
        Workspace* origin = inventoryWorkspace(*source);
        if (origin == nullptr || origin->group() == nullptr) {
          return true;
        }
        Workspace* target = stepWorkspace(*origin->group(), origin->index(), Direction);
        if (target == nullptr || target == origin) {
          return true;
        }
        if (View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr)) {
          moveViewToWorkspace(server, *view, *target);
        }
      }
      return true;
    }

    template <int Direction> bool actionConsume(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        invalidateHoverFocusAfterSceneChange(server, workspace->consumeFocused(Direction));
        finishFocusedMove(server, move);
      }
      return true;
    }

    template <int Direction>
    bool actionConsumeOrExpel(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        const bool changed = workspace->expelFocused(Direction) || workspace->consumeFocused(Direction);
        invalidateHoverFocusAfterSceneChange(server, changed);
        finishFocusedMove(server, move);
      }
      return true;
    }

    // The mirror of actionConsume: pulls the neighboring column's window in, leaving focus where it was.
    template <int Direction> bool actionConsumeFrom(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        invalidateHoverFocusAfterSceneChange(server, workspace->consumeFromFocused(Direction));
      }
      return true;
    }

    template <int Direction> bool actionCycleWidth(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        invalidateHoverFocusAfterSceneChange(server, workspace->cycleFocusedWidth(Direction));
      }
      return true;
    }

    template <int Direction> bool actionCycleHeight(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        invalidateHoverFocusAfterSceneChange(server, workspace->cycleFocusedHeight(Direction));
      }
      return true;
    }

    bool actionSetWidth(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (const auto* arg = payloadIf<FractionArg>(bind)) {
          invalidateHoverFocusAfterSceneChange(server, workspace->setFocusedWidth(arg->fraction));
        }
      }
      return true;
    }

    bool actionModifyWidth(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (const auto* arg = payloadIf<FractionArg>(bind)) {
          invalidateHoverFocusAfterSceneChange(server, workspace->modifyFocusedWidth(arg->fraction));
        }
      }
      return true;
    }

    bool actionSetHeight(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (const auto* arg = payloadIf<FractionArg>(bind)) {
          invalidateHoverFocusAfterSceneChange(server, workspace->setFocusedHeight(arg->fraction));
        }
      }
      return true;
    }

    bool actionModifyHeight(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (const auto* arg = payloadIf<FractionArg>(bind)) {
          invalidateHoverFocusAfterSceneChange(server, workspace->modifyFocusedHeight(arg->fraction));
        }
      }
      return true;
    }

    // Edge-anchored resize: `Edges` names the edge that moves and the opposite
    // one stays put, so a positive argument grows the window there until the size
    // saturates.
    template <uint32_t Edges> bool actionResizeEdge(Server& server, const Keybind& bind, std::string* /*error*/) {
      const auto* arg = payloadIf<FractionArg>(bind);
      if (arg == nullptr) {
        return true;
      }
      if (Workspace* workspace = windowActionWorkspace(server)) {
        invalidateHoverFocusAfterSceneChange(server, workspace->resizeFocusedEdge(Edges, arg->fraction));
      }
      return true;
    }

    bool actionToggleMaximize(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->toggleFocusedFullWidth();
      }
      return true;
    }

    bool actionToggleMaximizeToEdges(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->toggleFocusedMaximizedToEdges();
      }
      return true;
    }

    bool actionToggleFullscreen(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        invalidateHoverFocusAfterSceneChange(server, workspace->toggleFocusedFullscreen());
      }
      return true;
    }

    bool actionToggleWindowedFullscreen(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr);
          view != nullptr && view->mapped()) {
        view->toggleWindowedFullscreen();
      }
      return true;
    }

    bool actionToggleFloating(Server& server, const Keybind& bind, std::string* error) {
      if (const std::string_view id = windowIdArg(bind); !id.empty()) {
        const auto target = placementTarget(server, id);
        if (!target.has_value()) {
          if (error != nullptr) {
            *error = target.error();
          }
          return false;
        }
        View* view = *target;
        if (view->workspace() != nullptr && view->workspace()->layoutMode() == LayoutMode::Stacking) {
          return reject(error, "window-toggle-floating needs a tiling layout");
        }
        view->toggleFloating(false);
        return true;
      }
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (workspace->layoutMode() == LayoutMode::Stacking) {
          return reject(error, "window-toggle-floating needs a tiling layout");
        }
        workspace->toggleFocusedFloating();
      }
      return true;
    }

    bool actionTogglePinned(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      View* view = placementTarget(server, {}, FocusSource::Seat).value_or(nullptr);
      if (view == nullptr) {
        return true;
      }
      // Pinning a scratchpad window takes it out of the scratchpad: it returns to the workspace under the pad, keeping
      // its saved tiled state for a later unpin, and is pinned there.
      if (ScratchpadManager* scratchpad = server.scratchpadManager(); scratchpad != nullptr
          && scratchpad->contains(view)
          && !view->scheduledFullscreen()
          && !view->currentFullscreen()) {
        DesktopOutput* output = scratchpad->outputFor(view);
        Workspace* target = output != nullptr && server.workspaceInventory().groupOn(output) != nullptr
            ? server.workspaceInventory().groupOn(output)->active()
            : nullptr;
        if (target == nullptr || !scratchpad->restoreToWorkspace(view, target)) {
          return true;
        }
      }
      view->togglePinned();
      return true;
    }

    bool actionWindowSetRegion(Server& server, const Keybind& bind, std::string* error) {
      View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr);
      if (view == nullptr
          || view->tiled()
          || view->workspace() == nullptr
          || view->workspace()->layoutMode() != LayoutMode::Stacking) {
        return reject(error, "window-set-region needs a floating window in the stacking layout");
      }
      const auto* arg = payloadIf<WindowRegionArg>(bind);
      if (arg == nullptr || !view->setRegion(arg->region)) {
        return reject(
            error, "window-set-region: the window cannot fit that region or its current state prevents placement"
        );
      }
      return true;
    }

    bool actionWindowClearRegion(Server& server, const Keybind&, std::string*) {
      if (View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr)) {
        view->clearRegion();
      }
      return true;
    }

    bool actionWindowCenter(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      const FocusedMove move = beginFocusedMove(server);
      if (View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr)) {
        view->centerFloating();
      }
      finishFocusedMove(server, move);
      return true;
    }

    bool actionWindowMoveTo(Server& server, const Keybind& bind, std::string* error) {
      if (const auto* arg = payloadIf<WindowMoveToArg>(bind); arg != nullptr) {
        const auto target = placementTarget(server, arg->id);
        if (!target.has_value()) {
          return reject(error, target.error());
        }
        if (*target == nullptr) {
          return reject(error, "no focused window");
        }
        const FocusedMove move = beginFocusedMove(server);
        (*target)->moveFloatingTo(arg->position);
        finishFocusedMove(server, move);
      }
      return true;
    }

    bool actionWindowMoveBy(Server& server, const Keybind& bind, std::string* error) {
      if (const auto* arg = payloadIf<WindowMoveByArg>(bind); arg != nullptr) {
        const auto target = placementTarget(server, arg->id);
        if (!target.has_value()) {
          return reject(error, target.error());
        }
        if (*target == nullptr) {
          return reject(error, "no focused window");
        }
        const FocusedMove move = beginFocusedMove(server);
        (*target)->moveFloatingBy(arg->deltaX, arg->deltaY);
        finishFocusedMove(server, move);
      }
      return true;
    }

    bool actionColumnCenter(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (workspace->layoutMode() != LayoutMode::Scrolling) {
          return reject(error, "column-center requires the scrolling layout");
        }
        workspace->centerFocusedColumn();
      }
      return true;
    }

    template <int Direction> bool actionFocusCycle(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (Workspace* workspace = focusActionWorkspace(server, bind)) {
        if (View* target = workspace->cycleFocusTarget(Direction)) {
          focusWindowFromNavigation(server, target);
        }
      }
      return true;
    }

    template <int Direction> bool actionSwapCycle(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        workspace->swapFocusedInCycle(Direction);
        finishFocusedMove(server, move);
      }
      return true;
    }

    template <bool Horizontal, int Direction>
    bool actionSwapDirectional(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        const FocusedMove move = beginFocusedMove(server);
        workspace->swapFocusedInDirection(Horizontal, Direction);
        finishFocusedMove(server, move);
      }
      return true;
    }

    bool actionLayoutMasterCountIncrease(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->increaseMasterCount();
      }
      return true;
    }

    bool actionLayoutMasterCountDecrease(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        workspace->decreaseMasterCount();
      }
      return true;
    }

    bool actionLayoutToggleSplit(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (Workspace* workspace = windowActionWorkspace(server)) {
        if (workspace->layoutMode() != LayoutMode::Dwindle) {
          return reject(error, "layout-toggle-split requires the dwindle layout");
        }
        workspace->toggleDwindleSplit();
      }
      return true;
    }

    template <bool Warp> bool actionWindowFocusId(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<WindowIdArg>(bind);
      if (arg == nullptr || arg->id.empty()) {
        if (error != nullptr) {
          *error = Warp ? "window-focus-warp requires a window id" : "window-focus requires a window id";
        }
        return false;
      }
      const auto target = placementTarget(server, arg->id);
      if (!target.has_value()) {
        if (error != nullptr) {
          *error = target.error();
        }
        return false;
      }
      View* view = *target;
      if (ScratchpadManager* scratchpad = server.scratchpadManager();
          scratchpad != nullptr && scratchpad->contains(view) && !view->onActiveWorkspace()) {
        // Hidden scratchpad entries fail FocusManager's visibility gate. Summon
        // their pad using the normal pointer-output policy, then select the
        // exact requested entry below without briefly focusing its remembered
        // window first.
        if (DesktopOutput* output = server.desktopOutputs().preferred(); output != nullptr) {
          scratchpad->summon(scratchpad->nameFor(view), output, view);
        }
      }
      server.focus().focusView(view, FocusReason::ForeignActivation);
      if constexpr (Warp) {
        warpCursorToWindow(server, *view);
      } else {
        maybeWarpCursorToWindow(server, view);
      }
      return true;
    }

    bool actionWindowFocusLast(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      View* current = placementTarget(server, {}, FocusSource::Seat).value_or(nullptr);
      for (const auto& entry : server.registry().placementRoots()) {
        View* target = entry.get();
        if (target == current || !target->mapped() || target->minimized() || target->workspace() == nullptr) {
          continue;
        }
        server.focus().focusView(target, FocusReason::ForeignActivation);
        maybeWarpCursorToWindow(server, target);
        break;
      }
      return true;
    }

    bool actionWorkspaceFocusLast(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      Workspace* current = server.workspaceInventory().active();
      if (current == nullptr) {
        return true;
      }
      WorkspaceGroup* currentGroup = current->group();
      server.workspaceInventory().syncFocused();
      Workspace* target = server.workspaceInventory().lastFocused();
      if (target == nullptr || target == current || !target->attached()) {
        target = currentGroup != nullptr ? currentGroup->previous() : nullptr;
      }
      if (target == nullptr || target == current || target->group() == nullptr) {
        return true;
      }
      DesktopOutput* preferred = server.desktopOutputs().preferred();
      WorkspaceGroup* targetGroup = target->group();
      targetGroup->select(target);
      if (DesktopOutput* destination = targetGroup->output(); destination != nullptr && destination != preferred) {
        warpToOutputCenter(server, *destination);
      } else {
        Workspace* selected = targetGroup->active();
        maybeWarpCursorToWindow(server, selected != nullptr ? selected->focusedView() : nullptr);
      }
      return true;
    }

    bool actionFocusSwitchFloating(Server& server, const Keybind& bind, std::string* /*error*/) {
      Workspace* workspace = focusActionWorkspace(server, bind);
      if (workspace == nullptr) {
        return true;
      }
      View* focused =
          placementTarget(server, {}, bind.wheel != WheelDirection::None ? FocusSource::Layout : FocusSource::Seat)
              .value_or(nullptr);
      const bool seekFloating = focused == nullptr || !focused->floating();
      View* target = nullptr;
      for (const auto& entry : server.registry().placementRoots()) {
        View* view = entry.get();
        if (view == focused || !view->mapped() || view->minimized() || view->workspace() != workspace) {
          continue;
        }
        if (view->floating() != seekFloating) {
          continue;
        }
        target = view;
        break;
      }
      if (target != nullptr && target != focused) {
        focusWindowFromNavigation(server, target);
      }
      return true;
    }

    // Workspaces
    bool actionWorkspace(Server& server, const Keybind& bind, std::string* error) {
      const auto* selector = payloadIf<WorkspaceArg>(bind);
      if (selector == nullptr) {
        return reject(error, "action carries no workspace selector");
      }
      if (bind.action == KeybindAction::WindowMoveToWorkspace
          || bind.action == KeybindAction::WindowMoveToWorkspaceSilent) {
        View* view = placementTarget(server, {}, FocusSource::Scratchpad).value_or(nullptr);
        if (view == nullptr && server.focus().scratchpadHoldsFocus()) {
          return true;
        }
        const bool follow = bind.action == KeybindAction::WindowMoveToWorkspace;
        if (view == nullptr) {
          view = placementTarget(server, {}, FocusSource::Recent).value_or(nullptr);
        }
        if (view == nullptr && !follow) {
          // Nothing to move: no-op without materializing an empty workspace.
          return true;
        }
        const std::expected<Workspace*, std::string> target = resolveWorkspaceSelector(server, *selector, true);
        if (!target.has_value()) {
          return reject(error, target.error());
        }
        if (view != nullptr) {
          moveViewToWorkspace(server, *view, **target, follow);
          return true;
        }
        WorkspaceGroup* group = (*target)->group();
        group->select(*target);
        if (DesktopOutput* destination = group->output();
            destination != nullptr && destination != server.desktopOutputs().preferred()) {
          warpToOutputCenter(server, *destination);
        }
        return true;
      }
      if (bind.action == KeybindAction::ColumnMoveToWorkspace) {
        if (windowActionWorkspace(server) == nullptr) {
          return true;
        }
        const std::expected<Workspace*, std::string> target = resolveWorkspaceSelector(server, *selector, true);
        if (!target.has_value()) {
          return reject(error, target.error());
        }
        moveFocusedColumnToWorkspace(server, **target);
        return true;
      }

      const std::expected<Workspace*, std::string> target = resolveWorkspaceSelector(server, *selector, true);
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      Workspace* destinationWs = *target;
      WorkspaceGroup* targetGroup = destinationWs->group();
      DesktopOutput* preferred = server.desktopOutputs().preferred();
      WorkspaceGroup* focusedGroup = preferred != nullptr ? server.workspaceInventory().groupOn(preferred) : nullptr;
      const bool pull = std::holds_alternative<WorkspaceName>(selector->reference)
          && (selector->pull || config().workspaces.crossOutputSwitch == CrossOutputSwitch::Pull);
      if (pull && focusedGroup != nullptr && targetGroup != nullptr && targetGroup != focusedGroup) {
        // Pulling moves the workspace here and never sends this output's workspace away: both outputs keep their
        // own inventories, and the source shows its previous workspace.
        std::string transferError;
        server.workspaceInventory().syncFocused();
        if (!targetGroup->transferTo(*destinationWs, *focusedGroup, &transferError, true)) {
          return reject(error, transferError);
        }
        server.workspaceInventory().recordFocused(destinationWs);
        server.cursor()->constraints().clear();
        server.focus().refocus(preferred);
        server.cursor()->refocusAfterSceneChange();
        return true;
      }

      targetGroup->select(destinationWs);
      if (DesktopOutput* destination = targetGroup->output(); destination != nullptr && destination != preferred) {
        warpToOutputCenter(server, *destination);
      }
      return true;
    }

    template <int Direction>
    bool actionWorkspaceAdjacent(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      Workspace* workspace = server.workspaceInventory().active();
      if (workspace == nullptr) {
        return true;
      }
      WorkspaceGroup* group = workspace->group();
      if (group == nullptr) {
        return true;
      }
      Workspace* target = group->active();
      for (size_t visited = 0; visited < group->workspaceCount(); ++visited) {
        target = stepWorkspace(*group, target->index(), Direction);
        if (target == nullptr || target == group->active()) {
          return true;
        }
        if (!config().workspaces.skipEmpty || target->hasViews()) {
          group->select(target);
          return true;
        }
      }
      return true;
    }

    template <int Direction, bool Follow>
    bool actionWindowMoveToWorkspaceAdjacent(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      View* scratchpadView = placementTarget(server, {}, FocusSource::Scratchpad).value_or(nullptr);
      DesktopOutput* scratchpadOutput =
          scratchpadView != nullptr ? server.scratchpadManager()->outputFor(scratchpadView) : nullptr;
      Workspace* workspace =
          scratchpadOutput != nullptr && server.workspaceInventory().groupOn(scratchpadOutput) != nullptr
          ? server.workspaceInventory().groupOn(scratchpadOutput)->active()
          : windowActionWorkspace(server);
      if (workspace == nullptr || workspace->group() == nullptr) {
        return true;
      }
      Workspace* target = stepWorkspace(*workspace->group(), workspace->index(), Direction);
      if (target == nullptr || target == workspace) {
        return true;
      }
      View* view = scratchpadView != nullptr ? scratchpadView
                                             : placementTarget(server, {}, FocusSource::Layout).value_or(nullptr);
      if (view != nullptr) {
        moveViewToWorkspace(server, *view, *target, Follow);
      }
      return true;
    }

    template <int Direction>
    bool actionColumnMoveToWorkspaceAdjacent(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      Workspace* source = windowActionWorkspace(server);
      Workspace* origin = source != nullptr ? inventoryWorkspace(*source) : nullptr;
      if (origin == nullptr || origin->group() == nullptr) {
        return true;
      }
      Workspace* target = stepWorkspace(*origin->group(), origin->index(), Direction);
      if (target == nullptr || target == origin) {
        return true;
      }
      moveFocusedColumnToWorkspace(server, *target);
      return true;
    }

    bool actionWorkspaceSetLayout(Server& server, const Keybind& bind, std::string* /*error*/) {
      Workspace* workspace = pointerActionWorkspace(server);
      if (workspace == nullptr) {
        return true;
      }
      const auto* arg = payloadIf<LayoutModeArg>(bind);
      if (arg == nullptr) {
        return true;
      }
      static constexpr std::array kFullCycle{
          LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master, LayoutMode::Stacking
      };
      const std::span<const LayoutMode> cycle = arg->toggleSequence.empty()
          ? std::span<const LayoutMode>(kFullCycle)
          : std::span<const LayoutMode>(arg->toggleSequence);
      // A mode outside the cycle, or its last mode, toggles to the first.
      const auto current = std::ranges::find(cycle, workspace->layoutMode());
      const bool wrap = current == cycle.end() || std::next(current) == cycle.end();
      const LayoutMode desired = arg->mode.value_or(wrap ? cycle.front() : *std::next(current));
      if (desired == workspace->layoutMode()) {
        return true;
      }
      workspace->overrideLayoutMode(desired);
      // The layout behind an interactive tiled resize is being replaced; drop
      // the stale session, same as the config-reload layout swap.
      server.cursor()->grab().cancelStaleTiledResize();
      return true;
    }

    bool actionWorkspaceArrange(Server& server, const Keybind& bind, std::string* error) {
      Workspace* workspace = pointerActionWorkspace(server);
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
      if (!workspace->arrangeFloatingWithLayout(arg->mode, &focusedTarget)) {
        return true;
      }
      invalidateHoverFocusAfterSceneChange(server, true);
      // Warp to the box the focused window is heading for. warpToView() would pair the new origin with the size
      // still presented at the start of the resize animation, which can put the pointer over a neighbouring tile.
      const Overview* overview = server.overview();
      if (!wlr_box_empty(&focusedTarget)
          && config().input.cursor.followsFocus
          && (overview == nullptr || !overview->active())) {
        server.cursor()->warpToPreservingFocus(
            focusedTarget.x + (focusedTarget.width / 2.0), focusedTarget.y + (focusedTarget.height / 2.0)
        );
      }
      return true;
    }

    template <int Direction> bool actionWorkspaceMove(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      Workspace* workspace = server.workspaceInventory().active();
      if (workspace == nullptr || workspace->group() == nullptr) {
        return true;
      }
      workspace->group()->moveActiveWorkspace(Direction);
      return true;
    }

    template <int Sign> bool actionLayoutScroll(Server& server, const Keybind& bind, std::string* /*error*/) {
      const int multiplier = bind.wheel != WheelDirection::None && tiledDragActive(server) ? 2 : 1;
      scrollActiveLayout<Sign>(server, multiplier);
      return true;
    }

    // Outputs
    bool focusOutput(Server& server, DesktopOutput& target) {
      warpToOutputCenter(server, target);
      server.focus().refocusExplicit(&target);
      WorkspaceGroup* group = server.workspaceInventory().groupOn(&target);
      Workspace* workspace = group != nullptr ? group->active() : nullptr;
      maybeWarpCursorToWindow(server, workspace != nullptr ? workspace->focusedView() : nullptr);
      return true;
    }

    template <wlr_direction D> bool actionOutputFocus(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = adjacentOutput(server, D, &message, windowActionOutput(server));
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return focusOutput(server, *target);
    }

    template <int Step> bool actionOutputFocusCycle(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = cycledOutput(server, Step, &message, windowActionOutput(server));
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return focusOutput(server, *target);
    }

    bool moveFocusedWindowToOutput(Server& server, DesktopOutput& target, std::string* error) {
      WorkspaceGroup* targetGroup = server.workspaceInventory().groupOn(&target);
      Workspace* destination = targetGroup != nullptr ? targetGroup->active() : nullptr;
      if (destination == nullptr) {
        return reject(error, "output has no workspace");
      }
      View* view = placementTarget(server, {}, FocusSource::Layout).value_or(nullptr);
      if (view == nullptr) {
        return true; // nothing focused: silent no-op
      }
      moveViewToWorkspace(server, *view, *destination);
      return true;
    }

    template <wlr_direction D>
    bool actionWindowMoveToOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (server.focus().scratchpadHoldsFocus()) {
        return true;
      }
      std::string message;
      DesktopOutput* target = adjacentOutput(server, D, &message, windowActionOutput(server));
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return moveFocusedWindowToOutput(server, *target, error);
    }

    template <int Step>
    bool actionWindowMoveToOutputCycle(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (server.focus().scratchpadHoldsFocus()) {
        return true;
      }
      std::string message;
      DesktopOutput* target = cycledOutput(server, Step, &message, windowActionOutput(server));
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return moveFocusedWindowToOutput(server, *target, error);
    }

    template <wlr_direction D>
    bool actionColumnMoveToOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
      if (server.focus().scratchpadHoldsFocus()) {
        return true;
      }
      std::string message;
      DesktopOutput* target = adjacentOutput(server, D, &message, windowActionOutput(server));
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      WorkspaceGroup* targetGroup = server.workspaceInventory().groupOn(target);
      Workspace* destination = targetGroup != nullptr ? targetGroup->active() : nullptr;
      if (destination == nullptr) {
        return reject(error, "output has no workspace");
      }
      moveFocusedColumnToWorkspace(server, *destination, D); // nothing focused: silent no-op
      return true;
    }

    bool moveWorkspaceToOutput(Server& server, Workspace* workspace, DesktopOutput& target, std::string* error) {
      WorkspaceGroup* destination = server.workspaceInventory().groupOn(&target);
      if (workspace == nullptr || destination == nullptr) {
        return reject(error, "output has no workspace");
      }
      if (!workspace->attached()) {
        return reject(error, "workspace is not attached to any output");
      }
      if (workspace->group() == destination) {
        return true;
      }
      if (!workspace->group()->transferTo(*workspace, *destination, error)) {
        return false;
      }
      if (View* focused = workspace->focusedView()) {
        server.focus().focusView(focused, FocusReason::Directional);
      } else {
        server.focus().refocusExplicit(&target);
      }
      warpToOutputCenter(server, target);
      return true;
    }

    bool actionWorkspaceMoveToNamedOutput(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<WorkspaceMoveToOutputArg>(bind);
      if (arg == nullptr) {
        return reject(error, "action carries no workspace transfer target");
      }
      const auto target = arg->destination == kCurrentOutputWord
          ? std::expected<DesktopOutput*, std::string>(DesktopOutput::from(server.desktopOutputs().preferredWlr()))
          : resolveOutputSelector(server, arg->destination);
      if (!target) {
        return reject(error, target.error());
      }
      if (*target == nullptr || !(*target)->desktopEnabled() || !(*target)->wlr()->enabled) {
        return reject(error, "output is not available: " + arg->destination);
      }
      const auto workspace = arg->workspace
          ? resolveWorkspaceSelector(server, *arg->workspace, false, true)
          : std::expected<Workspace*, std::string>(server.workspaceInventory().active());
      if (!workspace) {
        return reject(error, workspace.error());
      }
      return moveWorkspaceToOutput(server, *workspace, **target, error);
    }

    bool actionWorkspaceReturnHome(Server& server, const Keybind& bind, std::string* error) {
      const auto* arg = payloadIf<WorkspaceReturnHomeArg>(bind);
      if (arg == nullptr) {
        return reject(error, "action carries no workspace return target");
      }
      if (arg->all) {
        std::string message;
        server.workspaceInventory().returnAllHome(&message);
        if (!message.empty()) {
          return reject(error, std::move(message));
        }
        return true;
      }
      const auto workspace = arg->workspace
          ? resolveWorkspaceSelector(server, *arg->workspace, false, true)
          : std::expected<Workspace*, std::string>(server.workspaceInventory().active());
      if (!workspace) {
        return reject(error, workspace.error());
      }
      if (*workspace == nullptr) {
        return reject(error, "no active workspace");
      }
      std::string message;
      if (!server.workspaceInventory().returnHome(**workspace, &message)) {
        return reject(error, std::move(message));
      }
      return true;
    }

    template <wlr_direction D>
    bool actionWorkspaceMoveToOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = adjacentOutput(server, D, &message);
      return target != nullptr ? moveWorkspaceToOutput(server, server.workspaceInventory().active(), *target, error)
                               : reject(error, std::move(message));
    }

    template <int Step>
    bool actionWorkspaceMoveToOutputCycle(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = cycledOutput(server, Step, &message);
      return target != nullptr ? moveWorkspaceToOutput(server, server.workspaceInventory().active(), *target, error)
                               : reject(error, std::move(message));
    }

    // Exchanges every window of two workspaces, replaying each layout's own snapshot so split trees, ratios and
    // scroll offsets arrive unchanged. The seat stays on the source workspace's output unless follow-warp is on.
    bool swapWorkspaceWindows(Server& server, Workspace* sourceWs, Workspace* targetWs) {
      if (!sourceWs->hasViews() && !targetWs->hasViews()) {
        return true;
      }

      View* sourceFocused = sourceWs->focusedView();
      View* targetFocused = targetWs->focusedView();
      View* seatFocus = server.focus().seatWindow();

      double sourceScroll = 0.0;
      bool sourceCenteredRest = false;
      if (const ScrollingLayout* sc = sourceWs->scrollingLayout()) {
        sourceScroll = sc->scroll();
        sourceCenteredRest = sc->centeredRest();
      }

      double targetScroll = 0.0;
      bool targetCenteredRest = false;
      if (const ScrollingLayout* sc = targetWs->scrollingLayout()) {
        targetScroll = sc->scroll();
        targetCenteredRest = sc->centeredRest();
      }

      // The layout snapshots itself, so a dwindle split tree and a master area ratio survive the transfer the same
      // way scrolling's column widths do. restoreState refuses a snapshot from another mode, which is exactly the
      // case where no structure can be replayed: those windows keep their order and the destination layout shapes
      // them.
      const LayoutCapture sourceTiles = sourceWs->layout().captureState();
      const LayoutCapture targetTiles = targetWs->layout().captureState();

      const auto snapshotFloats = [](Workspace* ws) {
        std::vector<View*> floats;
        for (View* view : ws->allViews()) {
          if (view->floating() && !view->pinned()) {
            floats.push_back(view);
          }
        }
        return floats;
      };
      const std::vector<View*> sourceFloats = snapshotFloats(sourceWs);
      const std::vector<View*> targetFloats = snapshotFloats(targetWs);

      const auto transfer = [](const LayoutCapture& tiles, const std::vector<View*>& floats, Workspace* dest) {
        for (const LayoutMember& member : tiles.members) {
          if (member.view != nullptr) {
            member.view->moveToWorkspace(dest, /*attachToLayout=*/false);
          }
        }
        for (View* view : floats) {
          view->rememberFloatingPosition();
          view->moveToWorkspace(dest, /*attachToLayout=*/false);
        }
      };
      transfer(sourceTiles, sourceFloats, targetWs);
      transfer(targetTiles, targetFloats, sourceWs);

      const auto rebuild = [](Workspace* dest, const LayoutCapture& tiles, const std::vector<View*>& floats) {
        if (dest->layoutMode() == LayoutMode::Stacking) {
          for (const LayoutMember& member : tiles.members) {
            if (member.view != nullptr) {
              dest->layoutAttach(member.view);
            }
          }
        } else if (tiles.snapshot == nullptr || !dest->layout().restoreState(*tiles.snapshot, tiles.members)) {
          for (const LayoutMember& member : tiles.members) {
            if (member.view != nullptr) {
              dest->layout().insertView(member.view, static_cast<int>(dest->layout().columns().size()));
            }
          }
        }
        for (View* view : floats) {
          if (dest->layoutMode() != LayoutMode::Stacking && view->floatedByStackingLayout()) {
            view->setFloating(false, false);
          } else {
            view->restoreFloatingPosition();
          }
        }
      };
      rebuild(targetWs, sourceTiles, sourceFloats);
      rebuild(sourceWs, targetTiles, targetFloats);

      if (ScrollingLayout* sc = targetWs->scrollingLayout()) {
        sc->setScroll(sourceScroll, sourceCenteredRest);
        targetWs->clampScrollToRange();
      }

      if (ScrollingLayout* sc = sourceWs->scrollingLayout()) {
        sc->setScroll(targetScroll, targetCenteredRest);
        sourceWs->clampScrollToRange();
      }

      // Every transfer already handed each workspace a layout-aware replacement focus, so the remembered view is only
      // reinstated where it actually landed, and the fallback covers a workspace left with no focus at all.
      if (sourceFocused != nullptr && sourceFocused->workspace() == targetWs) {
        targetWs->setFocusedView(sourceFocused);
      } else if (targetWs->focusedView() == nullptr && targetWs->hasViews()) {
        targetWs->setFocusedView(targetWs->allViews().front());
      }

      if (targetFocused != nullptr && targetFocused->workspace() == sourceWs) {
        sourceWs->setFocusedView(targetFocused);
      } else if (sourceWs->focusedView() == nullptr && sourceWs->hasViews()) {
        sourceWs->setFocusedView(sourceWs->allViews().front());
      }

      // Without follow-warp, keep the seat on the pointer-selected source output and use the focus that arrived there.
      // With it enabled, retain the previously focused view so the seat and pointer travel together. Gesture avoids
      // revealing either target's column: the restored scroll offset above is what both strips must settle on.
      const bool followFocus = config().input.cursor.followsFocus;
      View* seatTarget =
          followFocus && seatFocus != nullptr && seatFocus->mapped() ? seatFocus : sourceWs->focusedView();
      if (seatTarget == nullptr && seatFocus != nullptr && seatFocus->mapped()) {
        seatTarget = seatFocus;
      }
      if (seatTarget != nullptr) {
        server.focus().focusView(seatTarget, FocusReason::Gesture);
        if (followFocus) {
          finishWorkspaceTransfer(server, *seatTarget);
        }
      }

      sourceWs->markArrange(true);
      targetWs->markArrange(true);

      return true;
    }

    bool swapActiveWorkspaceWindows(
        Server& server, DesktopOutput* sourceOutput, DesktopOutput* targetOutput, std::string* error
    ) {
      if (sourceOutput == nullptr || targetOutput == nullptr || sourceOutput == targetOutput) {
        return reject(error, "invalid outputs for swap");
      }
      WorkspaceGroup* sourceGroup = server.workspaceInventory().groupOn(sourceOutput);
      WorkspaceGroup* targetGroup = server.workspaceInventory().groupOn(targetOutput);
      if (sourceGroup == nullptr || targetGroup == nullptr) {
        return reject(error, "output has no workspace group");
      }
      Workspace* sourceWs = sourceGroup->active();
      Workspace* targetWs = targetGroup->active();
      if (sourceWs == nullptr || targetWs == nullptr) {
        return reject(error, "output has no active workspace");
      }
      return swapWorkspaceWindows(server, sourceWs, targetWs);
    }

    // Swaps the active workspace's windows with any selected workspace, on this or another output, then follows them:
    // the selected workspace becomes active and keeps the arrangement the windows had. Workspace names and indices stay
    // where they are, so this is how a fixed-name layout "renumbers" a workspace.
    bool actionWorkspaceSwap(Server& server, const Keybind& bind, std::string* error) {
      const auto* selector = payloadIf<WorkspaceArg>(bind);
      if (selector == nullptr) {
        return reject(error, "action carries no workspace selector");
      }
      const std::expected<Workspace*, std::string> target = resolveWorkspaceSelector(server, *selector);
      if (!target.has_value()) {
        return reject(error, target.error());
      }
      Workspace* source = server.workspaceInventory().active();
      if (source == nullptr) {
        return reject(error, "no active workspace");
      }
      Workspace* destination = *target;
      if (destination == source) {
        return true;
      }
      if (!swapWorkspaceWindows(server, source, destination)) {
        return false;
      }

      WorkspaceGroup* group = destination->group();
      group->select(destination);
      if (View* focused = destination->focusedView(); focused != nullptr && focused->mapped()) {
        server.focus().focusView(focused, FocusReason::Gesture);
        finishWorkspaceTransfer(server, *focused);
      } else if (
          DesktopOutput* output = group->output(); output != nullptr && output != server.desktopOutputs().preferred()
      ) {
        warpToOutputCenter(server, *output);
      }
      return true;
    }

    template <wlr_direction D>
    bool actionWorkspaceSwapActiveOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = adjacentOutput(server, D, &message);
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return swapActiveWorkspaceWindows(server, server.desktopOutputs().preferred(), target, error);
    }

    template <int Step>
    bool actionWorkspaceSwapActiveOutputCycle(Server& server, const Keybind& /*bind*/, std::string* error) {
      std::string message;
      DesktopOutput* target = cycledOutput(server, Step, &message);
      if (target == nullptr) {
        return reject(error, std::move(message));
      }
      return swapActiveWorkspaceWindows(server, server.desktopOutputs().preferred(), target, error);
    }

    // Overlays
    bool spreadMode(const Keybind& bind) {
      const auto* mode = payloadIf<OverviewModeArg>(bind);
      return mode != nullptr && mode->spread;
    }

    bool actionOverviewToggle(Server& server, const Keybind& bind, std::string* /*error*/) {
      server.overview()->toggle(spreadMode(bind));
      return true;
    }

    bool actionOverviewOpen(Server& server, const Keybind& bind, std::string* /*error*/) {
      server.overview()->open(spreadMode(bind));
      return true;
    }

    bool actionOverviewClose(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      server.overview()->close();
      return true;
    }

    bool actionWindowSwitcher(Server& server, const Keybind& bind, std::string* /*error*/) {
      if (bind.action == KeybindAction::WindowSwitcherClose) {
        server.overview()->switcher().cancel();
        return true;
      }
      const auto* arg = payloadIf<WindowSwitcherArg>(bind);
      server.overview()->switcher().cycle(
          arg != nullptr && arg->reverse, bind.action == KeybindAction::WindowSwitcherHold,
          server.bindings().modifiers(), arg == nullptr ? std::string_view{} : std::string_view{arg->scope},
          bind.action == KeybindAction::WindowSwitcherOpen
      );
      return true;
    }

    bool actionCheatsheetToggle(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Cheatsheet* sheet = server.overlays().cheatsheet()) {
        sheet->toggle();
      }
      return true;
    }

    bool actionCheatsheetOpen(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Cheatsheet* sheet = server.overlays().cheatsheet()) {
        sheet->show();
      }
      return true;
    }

    bool actionCheatsheetClose(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
      if (Cheatsheet* sheet = server.overlays().cheatsheet()) {
        sheet->hide();
      }
      return true;
    }

    // Scratchpad
    bool actionMoveToScratchpad(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      DesktopOutput* output = server.desktopOutputs().preferred();
      if (!name || output == nullptr) {
        return false;
      }
      View* view = placementTarget(server, {}, FocusSource::Workspace).value_or(nullptr);
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && (view == nullptr || scratchpad->moveToScratchpad(view, *name, output));
    }

    bool actionScratchpadToggle(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      DesktopOutput* output = server.desktopOutputs().preferred();
      if (!name || output == nullptr) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && scratchpad->toggle(*name, output);
    }

    template <int Direction>
    bool actionScratchpadWindowShowStep(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      DesktopOutput* output = server.desktopOutputs().preferred();
      if (!name || output == nullptr) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && scratchpad->showStep(*name, Direction, output);
    }

    template <int Direction> bool actionScratchpadWindowCycle(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      DesktopOutput* output = server.desktopOutputs().preferred();
      if (!name || output == nullptr) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && scratchpad->cycle(*name, Direction, output, server.focus().seatWindow());
    }

    bool actionRestoreFromScratchpad(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      if (!name) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && scratchpad->restoreFocused(*name);
    }

    // Restores the focused window if it is the scratchpad's focused entry, otherwise moves it into the scratchpad.
    bool actionToggleScratchpad(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      DesktopOutput* output = server.desktopOutputs().preferred();
      if (!name || output == nullptr) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      if (scratchpad == nullptr) {
        return false;
      }
      if (server.focus().scratchpadWindow() != nullptr && scratchpad->hasFocus(*name)) {
        return scratchpad->restoreFocused(*name);
      }
      View* view = placementTarget(server, {}, FocusSource::Workspace).value_or(nullptr);
      return view == nullptr || scratchpad->moveToScratchpad(view, *name, output);
    }

    bool actionScratchpadFocusNext(Server& server, const Keybind& bind, std::string* error) {
      const auto name = scratchpadName(server, bind, error);
      if (!name) {
        return false;
      }
      ScratchpadManager* scratchpad = server.scratchpadManager();
      return scratchpad != nullptr && scratchpad->focusNext(*name);
    }

    template <EffectKind Kind, EffectSlotAction Action>
    bool actionEffect(Server& server, const Keybind& bind, std::string* error) {
      std::string_view name;
      std::string_view target;
      if constexpr (Action == EffectSlotAction::Set || Action == EffectSlotAction::Cycle) {
        if constexpr (isViewEffect(Kind)) {
          const auto* arg = payloadIf<EffectWindowArg>(bind);
          if (arg == nullptr) {
            return reject(error, "action carries no window effect selector");
          }
          name = arg->name;
          target = arg->id;
        } else if constexpr (Kind == EffectKind::Screen) {
          const auto* arg = payloadIf<EffectScreenArg>(bind);
          if (arg == nullptr) {
            return reject(error, "action carries no screen effect selector");
          }
          name = arg->name;
          target = arg->output;
        } else {
          const auto* arg = payloadIf<EffectCursorArg>(bind);
          if (arg == nullptr) {
            return reject(error, "action carries no cursor effect selector");
          }
          name = arg->name;
        }
      } else if constexpr (isViewEffect(Kind)) {
        const auto* arg = payloadIf<WindowIdArg>(bind);
        if (arg == nullptr) {
          return reject(error, "action carries no window target");
        }
        target = arg->id;
      } else if constexpr (Kind == EffectKind::Screen) {
        const auto* arg = payloadIf<OutputArg>(bind);
        if (arg == nullptr) {
          return reject(error, "action carries no output target");
        }
        target = arg->output;
      } else if (!std::holds_alternative<std::monostate>(bind.payload)) {
        return reject(error, "cursor action does not accept a target");
      }
      EffectSlot* slot = nullptr;
      View* view = nullptr;
      DesktopOutput* output = nullptr;
      if constexpr (isViewEffect(Kind)) {
        const auto resolved = clientTarget(server, target);
        if (!resolved.has_value()) {
          return reject(error, resolved.error());
        }
        view = *resolved;
        if (view == nullptr || !view->mapped()) {
          return reject(error, "no focused window");
        }
        slot = &view->effectSlot(Kind);
      } else if constexpr (Kind == EffectKind::Screen) {
        if (target.empty()) {
          output = server.desktopOutputs().preferred();
        } else {
          // Explicit effect targets include disabled outputs, which retain their slots.
          for (const auto& candidate : server.outputs().all()) {
            if (outputNameMatch(candidate->identity(), target) != OutputNameMatch::None) {
              output = candidate.get();
              break;
            }
          }
        }
        if (output == nullptr) {
          return reject(error, target.empty() ? "no focused output" : "unknown output: " + std::string(target));
        }
        slot = &Output::from(output)->screenEffectSlot();
      } else {
        slot = &server.effectSelections().cursorSlot();
      }
      const EffectSlotActionResult result = server.effectSelections().apply(*slot, Kind, Action, name);
      if (result.error) {
        return reject(error, *result.error);
      }
      if (!result.changed) {
        return true;
      }
      // Preparation rebinds and schedules outputs, including static-effect removal.
      server.effects().prepare(server.renderer());
      if (view != nullptr) {
        view->refreshEffectSelection();
      }
      return true;
    }

    struct ActionHandler {
      KeybindAction action;
      ActionHandlerFn run;
    };

    constexpr ActionHandler kActionHandlerList[] = {
        {KeybindAction::Spawn, &actionSpawn},
        {KeybindAction::WindowClose, &actionWindowClose},
        {KeybindAction::WindowKill, &actionWindowKill},
        {KeybindAction::WindowMinimize, &actionWindowMinimize},
        {KeybindAction::WindowRestoreMinimized, &actionWindowRestoreMinimized},
        {KeybindAction::WorkspaceToggleShowDesktop, &actionWorkspaceToggleShowDesktop},
        {KeybindAction::SessionLock, &actionSessionLock},
        {KeybindAction::SessionQuit, &actionSessionQuit},
        {KeybindAction::WindowFocusLeft, &actionFocusAdjacent<-1>},
        {KeybindAction::WindowFocusRight, &actionFocusAdjacent<1>},
        {KeybindAction::WindowFocusOrOutputLeft, &actionFocusHorizontalOrOutput<-1, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowFocusOrOutputRight, &actionFocusHorizontalOrOutput<1, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowFocusUp, &actionFocusVertical<-1>},
        {KeybindAction::WindowFocusDown, &actionFocusVertical<1>},
        {KeybindAction::WindowFocusOrWorkspaceUp, &actionFocusVerticalOrWorkspace<-1>},
        {KeybindAction::WindowFocusOrWorkspaceDown, &actionFocusVerticalOrWorkspace<1>},
        {KeybindAction::WindowFocusSwitchFloating, &actionFocusSwitchFloating},
        {KeybindAction::WindowFocusOrOutputUp, &actionFocusVerticalOrOutput<-1, WLR_DIRECTION_UP>},
        {KeybindAction::WindowFocusOrOutputDown, &actionFocusVerticalOrOutput<1, WLR_DIRECTION_DOWN>},
        {KeybindAction::ColumnMoveLeft, &actionMoveColumn<-1>},
        {KeybindAction::ColumnMoveRight, &actionMoveColumn<1>},
        {KeybindAction::ColumnMoveToWorkspace, &actionWorkspace},
        {KeybindAction::ColumnMoveToWorkspaceNext, &actionColumnMoveToWorkspaceAdjacent<1>},
        {KeybindAction::ColumnMoveToWorkspacePrevious, &actionColumnMoveToWorkspaceAdjacent<-1>},
        {KeybindAction::WindowMoveOrOutputLeft, &actionMoveHorizontalOrOutput<-1, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowMoveOrOutputRight, &actionMoveHorizontalOrOutput<1, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowMoveUp, &actionMoveVertical<-1>},
        {KeybindAction::WindowMoveDown, &actionMoveVertical<1>},
        {KeybindAction::WindowMoveLeft, &actionMoveHorizontal<-1>},
        {KeybindAction::WindowMoveRight, &actionMoveHorizontal<1>},
        {KeybindAction::WindowMoveOrWorkspaceUp, &actionMoveVerticalOrWorkspace<-1>},
        {KeybindAction::WindowMoveOrWorkspaceDown, &actionMoveVerticalOrWorkspace<1>},
        {KeybindAction::WindowMoveOrOutputUp, &actionMoveVerticalOrOutput<-1, WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveOrOutputDown, &actionMoveVerticalOrOutput<1, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowConsumeLeft, &actionConsume<-1>},
        {KeybindAction::WindowConsumeOrExpelLeft, &actionConsumeOrExpel<-1>},
        {KeybindAction::WindowConsumeRight, &actionConsume<1>},
        {KeybindAction::WindowConsumeOrExpelRight, &actionConsumeOrExpel<1>},
        {KeybindAction::WindowConsumeFromLeft, &actionConsumeFrom<-1>},
        {KeybindAction::WindowConsumeFromRight, &actionConsumeFrom<1>},
        {KeybindAction::WindowCyclePrimaryExtent, &actionCycleWidth<1>},
        {KeybindAction::WindowCyclePrimaryExtentBack, &actionCycleWidth<-1>},
        {KeybindAction::WindowSetPrimaryExtent, &actionSetWidth},
        {KeybindAction::ToggleMaximize, &actionToggleMaximize},
        {KeybindAction::ToggleMaximizeToEdges, &actionToggleMaximizeToEdges},
        {KeybindAction::ToggleFullscreen, &actionToggleFullscreen},
        {KeybindAction::ToggleWindowedFullscreen, &actionToggleWindowedFullscreen},
        {KeybindAction::ToggleFloating, &actionToggleFloating},
        {KeybindAction::TogglePinned, &actionTogglePinned},
        {KeybindAction::WindowFocusNext, &actionFocusCycle<1>},
        {KeybindAction::WorkspaceSwitch, &actionWorkspace},
        {KeybindAction::WindowMoveToWorkspace, &actionWorkspace},
        {KeybindAction::WindowMoveToWorkspaceSilent, &actionWorkspace},
        {KeybindAction::WindowMoveToWorkspaceSilentNext, &actionWindowMoveToWorkspaceAdjacent<1, false>},
        {KeybindAction::WindowMoveToWorkspaceSilentPrevious, &actionWindowMoveToWorkspaceAdjacent<-1, false>},
        {KeybindAction::WindowMoveToWorkspaceNext, &actionWindowMoveToWorkspaceAdjacent<1, true>},
        {KeybindAction::WindowMoveToWorkspacePrevious, &actionWindowMoveToWorkspaceAdjacent<-1, true>},
        {KeybindAction::ConfigReload, &actionConfigReload},
        {KeybindAction::CursorHide, &actionCursorHide},
        {KeybindAction::CursorShow, &actionCursorShow},
        {KeybindAction::ZoomIn, &actionZoom<1>},
        {KeybindAction::ZoomOut, &actionZoom<-1>},
        {KeybindAction::ZoomReset, &actionZoom<0>},
        {KeybindAction::ScreenCastClear, &actionScreenCastClear},
        {KeybindAction::ScreenCastSetOutput, &actionScreenCastSetOutput},
        {KeybindAction::ScreenCastSetWindow, &actionScreenCastSetWindow},
        {KeybindAction::ScreenCastFollowWindow, &actionScreenCastFollowWindow},
        {KeybindAction::ScreenCastFollowOutput, &actionScreenCastFollowOutput},
        {KeybindAction::ScreenCastFollowStop, &actionScreenCastFollowStop},
        {KeybindAction::KeyboardLayoutNext, &actionKeyboardLayoutNext},
        {KeybindAction::KeyboardLayoutSet, &actionKeyboardLayoutSet},
        {KeybindAction::ShortcutsInhibitToggle, &actionShortcutsInhibitToggle},
        {KeybindAction::LayoutScrollDrag, &actionPointerDrag},
        {KeybindAction::LayoutScrollLeft, &actionLayoutScroll<-1>},
        {KeybindAction::LayoutScrollRight, &actionLayoutScroll<1>},
        {KeybindAction::LayoutScrollUp, &actionLayoutScroll<-1>},
        {KeybindAction::LayoutScrollDown, &actionLayoutScroll<1>},
        {KeybindAction::OverviewToggle, &actionOverviewToggle},
        {KeybindAction::OverviewOpen, &actionOverviewOpen},
        {KeybindAction::OverviewClose, &actionOverviewClose},
        {KeybindAction::WindowSwitcherOpen, &actionWindowSwitcher},
        {KeybindAction::WindowSwitcherClose, &actionWindowSwitcher},
        {KeybindAction::WindowSwitcherCycle, &actionWindowSwitcher},
        {KeybindAction::WindowSwitcherHold, &actionWindowSwitcher},
        {KeybindAction::CheatsheetToggle, &actionCheatsheetToggle},
        {KeybindAction::CheatsheetOpen, &actionCheatsheetOpen},
        {KeybindAction::CheatsheetClose, &actionCheatsheetClose},
        {KeybindAction::WindowMoveToScratchpad, &actionMoveToScratchpad},
        {KeybindAction::ScratchpadToggle, &actionScratchpadToggle},
        {KeybindAction::WindowRestoreFromScratchpad, &actionRestoreFromScratchpad},
        {KeybindAction::WindowToggleScratchpad, &actionToggleScratchpad},
        {KeybindAction::ScratchpadFocusNext, &actionScratchpadFocusNext},
        {KeybindAction::Submap, &actionSubmap},
        {KeybindAction::WindowFocusId, &actionWindowFocusId<false>},
        {KeybindAction::WindowFocusWarpId, &actionWindowFocusId<true>},
        {KeybindAction::WorkspaceNext, &actionWorkspaceAdjacent<1>},
        {KeybindAction::WorkspacePrevious, &actionWorkspaceAdjacent<-1>},
        {KeybindAction::OutputFocusLeft, &actionOutputFocus<WLR_DIRECTION_LEFT>},
        {KeybindAction::OutputFocusRight, &actionOutputFocus<WLR_DIRECTION_RIGHT>},
        {KeybindAction::OutputFocusUp, &actionOutputFocus<WLR_DIRECTION_UP>},
        {KeybindAction::OutputFocusDown, &actionOutputFocus<WLR_DIRECTION_DOWN>},
        {KeybindAction::OutputFocusNext, &actionOutputFocusCycle<1>},
        {KeybindAction::OutputFocusPrevious, &actionOutputFocusCycle<-1>},
        {KeybindAction::WindowMoveToOutputLeft, &actionWindowMoveToOutput<WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowMoveToOutputRight, &actionWindowMoveToOutput<WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowMoveToOutputUp, &actionWindowMoveToOutput<WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveToOutputDown, &actionWindowMoveToOutput<WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowMoveToOutputNext, &actionWindowMoveToOutputCycle<1>},
        {KeybindAction::WindowMoveToOutputPrevious, &actionWindowMoveToOutputCycle<-1>},
        {KeybindAction::ColumnMoveToOutputLeft, &actionColumnMoveToOutput<WLR_DIRECTION_LEFT>},
        {KeybindAction::ColumnMoveToOutputRight, &actionColumnMoveToOutput<WLR_DIRECTION_RIGHT>},
        {KeybindAction::ColumnMoveToOutputUp, &actionColumnMoveToOutput<WLR_DIRECTION_UP>},
        {KeybindAction::ColumnMoveToOutputDown, &actionColumnMoveToOutput<WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceMoveToOutput, &actionWorkspaceMoveToNamedOutput},
        {KeybindAction::WorkspaceMoveToOutputLeft, &actionWorkspaceMoveToOutput<WLR_DIRECTION_LEFT>},
        {KeybindAction::WorkspaceMoveToOutputRight, &actionWorkspaceMoveToOutput<WLR_DIRECTION_RIGHT>},
        {KeybindAction::WorkspaceMoveToOutputUp, &actionWorkspaceMoveToOutput<WLR_DIRECTION_UP>},
        {KeybindAction::WorkspaceMoveToOutputDown, &actionWorkspaceMoveToOutput<WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceMoveToOutputNext, &actionWorkspaceMoveToOutputCycle<1>},
        {KeybindAction::WorkspaceMoveToOutputPrevious, &actionWorkspaceMoveToOutputCycle<-1>},
        {KeybindAction::WorkspaceSwapActiveOutputLeft, &actionWorkspaceSwapActiveOutput<WLR_DIRECTION_LEFT>},
        {KeybindAction::WorkspaceSwapActiveOutputRight, &actionWorkspaceSwapActiveOutput<WLR_DIRECTION_RIGHT>},
        {KeybindAction::WorkspaceSwapActiveOutputUp, &actionWorkspaceSwapActiveOutput<WLR_DIRECTION_UP>},
        {KeybindAction::WorkspaceSwapActiveOutputDown, &actionWorkspaceSwapActiveOutput<WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceSwapActiveOutputNext, &actionWorkspaceSwapActiveOutputCycle<1>},
        {KeybindAction::WorkspaceSwapActiveOutputPrevious, &actionWorkspaceSwapActiveOutputCycle<-1>},
        {KeybindAction::WorkspaceSwap, &actionWorkspaceSwap},
        {KeybindAction::WindowModifyPrimaryExtent, &actionModifyWidth},
        {KeybindAction::WindowCenter, &actionWindowCenter},
        {KeybindAction::WindowMoveTo, &actionWindowMoveTo},
        {KeybindAction::WindowMoveBy, &actionWindowMoveBy},
        {KeybindAction::WindowMoveDrag, &actionPointerDrag},
        {KeybindAction::WindowResizeDrag, &actionPointerDrag},
        {KeybindAction::WorkspaceSetLayout, &actionWorkspaceSetLayout},
        {KeybindAction::DpmsOff, &actionDpms<false>},
        {KeybindAction::DpmsOn, &actionDpms<true>},
        {KeybindAction::OutputDisable, &actionOutputEnablement<OutputEnableAction::Disable>},
        {KeybindAction::OutputEnable, &actionOutputEnablement<OutputEnableAction::Enable>},
        {KeybindAction::OutputToggle, &actionOutputEnablement<OutputEnableAction::Toggle>},
        {KeybindAction::WorkspaceMoveDown, &actionWorkspaceMove<1>},
        {KeybindAction::WorkspaceMoveUp, &actionWorkspaceMove<-1>},
        {KeybindAction::ColumnCenter, &actionColumnCenter},
        {KeybindAction::ColumnFocusFirst, &actionFocusFirstColumn},
        {KeybindAction::ColumnFocusLast, &actionFocusLastColumn},
        {KeybindAction::ColumnMoveToFirst, &actionMoveColumnFirst},
        {KeybindAction::ColumnMoveToLast, &actionMoveColumnLast},
        {KeybindAction::WindowFocusPrevious, &actionFocusCycle<-1>},
        {KeybindAction::WindowSwapNext, &actionSwapCycle<1>},
        {KeybindAction::WindowSwapPrevious, &actionSwapCycle<-1>},
        {KeybindAction::WindowSwapLeft, &actionSwapDirectional<true, -1>},
        {KeybindAction::WindowSwapRight, &actionSwapDirectional<true, 1>},
        {KeybindAction::WindowSwapUp, &actionSwapDirectional<false, -1>},
        {KeybindAction::WindowSwapDown, &actionSwapDirectional<false, 1>},
        {KeybindAction::LayoutMasterCountIncrease, &actionLayoutMasterCountIncrease},
        {KeybindAction::LayoutMasterCountDecrease, &actionLayoutMasterCountDecrease},
        {KeybindAction::WindowSetSecondaryExtent, &actionSetHeight},
        {KeybindAction::WindowModifySecondaryExtent, &actionModifyHeight},
        {KeybindAction::WindowModifyWidthLeft, &actionResizeEdge<WLR_EDGE_LEFT>},
        {KeybindAction::WindowModifyWidthRight, &actionResizeEdge<WLR_EDGE_RIGHT>},
        {KeybindAction::WindowModifyHeightUp, &actionResizeEdge<WLR_EDGE_TOP>},
        {KeybindAction::WindowModifyHeightDown, &actionResizeEdge<WLR_EDGE_BOTTOM>},
        {KeybindAction::WindowCycleSecondaryExtent, &actionCycleHeight<1>},
        {KeybindAction::WindowCycleSecondaryExtentBack, &actionCycleHeight<-1>},
        {KeybindAction::WindowFocusLast, &actionWindowFocusLast},
        {KeybindAction::WorkspaceFocusLast, &actionWorkspaceFocusLast},
        {KeybindAction::EffectBackdropSet, &actionEffect<EffectKind::Backdrop, EffectSlotAction::Set>},
        {KeybindAction::EffectBackdropCycle, &actionEffect<EffectKind::Backdrop, EffectSlotAction::Cycle>},
        {KeybindAction::EffectBackdropToggle, &actionEffect<EffectKind::Backdrop, EffectSlotAction::Toggle>},
        {KeybindAction::EffectBackdropReset, &actionEffect<EffectKind::Backdrop, EffectSlotAction::Reset>},
        {KeybindAction::EffectWindowSet, &actionEffect<EffectKind::Window, EffectSlotAction::Set>},
        {KeybindAction::EffectWindowCycle, &actionEffect<EffectKind::Window, EffectSlotAction::Cycle>},
        {KeybindAction::EffectWindowToggle, &actionEffect<EffectKind::Window, EffectSlotAction::Toggle>},
        {KeybindAction::EffectWindowReset, &actionEffect<EffectKind::Window, EffectSlotAction::Reset>},
        {KeybindAction::EffectBorderSet, &actionEffect<EffectKind::Border, EffectSlotAction::Set>},
        {KeybindAction::EffectBorderCycle, &actionEffect<EffectKind::Border, EffectSlotAction::Cycle>},
        {KeybindAction::EffectBorderToggle, &actionEffect<EffectKind::Border, EffectSlotAction::Toggle>},
        {KeybindAction::EffectBorderReset, &actionEffect<EffectKind::Border, EffectSlotAction::Reset>},
        {KeybindAction::EffectScreenSet, &actionEffect<EffectKind::Screen, EffectSlotAction::Set>},
        {KeybindAction::EffectScreenCycle, &actionEffect<EffectKind::Screen, EffectSlotAction::Cycle>},
        {KeybindAction::EffectScreenToggle, &actionEffect<EffectKind::Screen, EffectSlotAction::Toggle>},
        {KeybindAction::EffectScreenReset, &actionEffect<EffectKind::Screen, EffectSlotAction::Reset>},
        {KeybindAction::EffectCursorSet, &actionEffect<EffectKind::Cursor, EffectSlotAction::Set>},
        {KeybindAction::EffectCursorCycle, &actionEffect<EffectKind::Cursor, EffectSlotAction::Cycle>},
        {KeybindAction::EffectCursorToggle, &actionEffect<EffectKind::Cursor, EffectSlotAction::Toggle>},
        {KeybindAction::EffectCursorReset, &actionEffect<EffectKind::Cursor, EffectSlotAction::Reset>},
        {KeybindAction::ColumnToggleTabbed, &actionColumnToggleTabbed},
        {KeybindAction::ColumnSetDisplay, &actionColumnSetDisplay},
        {KeybindAction::ColumnFocusTabNext, &actionColumnFocusTabStep<1>},
        {KeybindAction::ColumnFocusTabPrevious, &actionColumnFocusTabStep<-1>},
        {KeybindAction::ColumnFocusTab, &actionColumnFocusTab},
        {KeybindAction::ColumnMoveTabNext, &actionColumnMoveTab<1>},
        {KeybindAction::ColumnMoveTabPrevious, &actionColumnMoveTab<-1>},
        {KeybindAction::ColumnToggleTabBar, &actionColumnTabBar<-1>},
        {KeybindAction::ColumnShowTabBar, &actionColumnTabBar<1>},
        {KeybindAction::ColumnHideTabBar, &actionColumnTabBar<0>},
        {KeybindAction::ScratchpadWindowShowNext, &actionScratchpadWindowShowStep<1>},
        {KeybindAction::ScratchpadWindowShowPrevious, &actionScratchpadWindowShowStep<-1>},
        {KeybindAction::ScratchpadWindowCycle, &actionScratchpadWindowCycle<1>},
        {KeybindAction::ScratchpadWindowCyclePrevious, &actionScratchpadWindowCycle<-1>},
        {KeybindAction::LayoutToggleSplit, &actionLayoutToggleSplit},
        {KeybindAction::OutputSdrWhite, &actionOutputSdrWhite},
        {KeybindAction::WindowSetRegion, &actionWindowSetRegion},
        {KeybindAction::WindowClearRegion, &actionWindowClearRegion},
        {KeybindAction::WorkspaceArrange, &actionWorkspaceArrange},
        {KeybindAction::WorkspaceReturnHome, &actionWorkspaceReturnHome},
        {KeybindAction::SpawnFloating, &actionSpawn},
        {KeybindAction::ScreenshotOutput, &actionScreenshot},
        {KeybindAction::ScreenshotAll, &actionScreenshot},
        {KeybindAction::ScreenshotWindow, &actionScreenshot},
        {KeybindAction::ScreenshotRegion, &actionScreenshot},
        {KeybindAction::WindowSetOpacity, &actionWindowSetOpacity},
        {KeybindAction::WindowModifyOpacity, &actionWindowModifyOpacity},
    };

    // Indexed by action. A duplicate, missing or sentinel entry fails to compile.
    consteval auto indexActionHandlers() {
      std::array<ActionHandlerFn, static_cast<size_t>(KeybindAction::Count)> handlers{};
      for (const ActionHandler& entry : kActionHandlerList) {
        ActionHandlerFn& slot = handlers[static_cast<size_t>(entry.action)];
        if (entry.action == KeybindAction::None || slot != nullptr) {
          throw "duplicate action handler";
        }
        slot = entry.run;
      }
      if (std::size(kActionHandlerList) != handlers.size() - 1) {
        throw "action without a handler";
      }
      return handlers;
    }

    constexpr auto kActionHandlers = indexActionHandlers();

  } // namespace

  bool activateWorkspaceById(Server& server, std::string_view id, const std::string& output) {
    DesktopOutput* target = server.desktopOutputs().named(output);
    if (target == nullptr || output != target->wlr()->name || server.workspaceInventory().groupOn(target) == nullptr) {
      return false;
    }
    WorkspaceGroup* group = server.workspaceInventory().groupOn(target);
    for (size_t i = 0; i < group->workspaceCount(); ++i) {
      Workspace* workspace = group->workspaceAt(i);
      if (workspace->id() != id) {
        continue;
      }
      // An exact target must not toggle back to the previous workspace (workspace/global_identity).
      if (group->active() != workspace) {
        group->select(workspace);
      } else {
        server.focus().refocus(target);
      }
      if (target->wlr() != server.desktopOutputs().preferredWlr()) {
        warpToOutputCenter(server, *target);
      }
      return true;
    }
    return false;
  }

  ActionHandlerFn actionHandlerFor(KeybindAction action) {
    const auto index = static_cast<size_t>(action);
    return index < kActionHandlers.size() ? kActionHandlers[index] : nullptr;
  }

  bool actionRegistryComplete() {
    std::array<bool, kActionHandlers.size()> advertised{};
    for (const ActionSpec& spec : actionSpecs()) {
      const auto index = static_cast<size_t>(spec.action);
      if (index == 0 || index >= advertised.size() || advertised[index] || kActionHandlers[index] == nullptr) {
        return false;
      }
      advertised[index] = true;
    }
    return std::ranges::all_of(advertised.begin() + 1, advertised.end(), [](bool present) { return present; });
  }

} // namespace umbriel
