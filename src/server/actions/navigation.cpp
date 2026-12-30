#include "server/actions/navigation.h"

#include "config/config.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

namespace umbriel {

  void Navigation::focusWindow(View& view) {
    if (Workspace* workspace = view.workspace()) {
      workspace->cover().endFullscreenOver(view);
    }
    m_focus.focusView(&view, FocusReason::Directional);
    pointerToWindow(&view);
  }

  void Navigation::revealWindow(View& view) {
    // Hidden scratchpad entries fail FocusManager's visibility gate. Summon their pad using the normal pointer-output
    // policy, so the caller can focus the exact requested entry without the pad first focusing its remembered window.
    DesktopOutput* output = m_outputs.preferred();
    if (output != nullptr && m_desktop.scratchpads.contains(&view) && !view.onActiveWorkspace()) {
      m_desktop.scratchpads.summon(m_desktop.scratchpads.nameFor(&view), output, &view);
    }
  }

  void Navigation::activateWindow(View& view, Pointer pointer) {
    m_focus.focusView(&view, FocusReason::ForeignActivation);
    if (pointer == Pointer::Warps) {
      m_cursor.warpToView(view);
    } else {
      pointerToWindow(&view);
    }
  }

  void Navigation::focusOutput(DesktopOutput& output) {
    pointerToOutput(output);
    m_focus.refocusExplicit(&output);
    const WorkspaceGroup* group = m_desktop.workspaces.groupOn(&output);
    const Workspace* workspace = group != nullptr ? group->active() : nullptr;
    pointerToWindow(workspace != nullptr ? workspace->focusedView() : nullptr);
  }

  void Navigation::selectWorkspace(Workspace& workspace) {
    WorkspaceGroup* group = workspace.group();
    group->select(&workspace);
    if (DesktopOutput* output = group->output(); output != nullptr && output != m_outputs.preferred()) {
      pointerToOutput(*output);
    }
  }

  void Navigation::showWorkspace(Workspace& workspace) {
    // An exact target must not toggle back to the previous workspace (workspace/global_identity).
    if (workspace.group()->active() != &workspace) {
      selectWorkspace(workspace);
      return;
    }
    DesktopOutput* output = workspace.group()->output();
    m_focus.refocus(output);
    if (output != m_outputs.preferred()) {
      pointerToOutput(*output);
    }
  }

  void Navigation::followWindowsTo(Workspace& workspace) {
    selectWorkspace(workspace);
    if (View* focused = workspace.focusedView(); focused != nullptr && focused->mapped()) {
      m_focus.focusView(focused, FocusReason::Gesture);
      followWindow(*focused);
    }
  }

  void Navigation::workspaceArrived(DesktopOutput& output) {
    m_cursor.constraints().clear();
    m_focus.refocus(&output);
    m_cursor.hover().refocusAfterSceneChange();
  }

  bool Navigation::pointerToWindow(View* view) {
    return view != nullptr && followsFocus() && m_cursor.warpToView(*view);
  }

  void Navigation::pointerToBox(const wlr_box& box) {
    if (!wlr_box_empty(&box) && followsFocus()) {
      m_cursor.warpToPreservingFocus(box.x + (box.width / 2.0), box.y + (box.height / 2.0));
    }
  }

  void Navigation::pointerToOutput(DesktopOutput& output) {
    const wlr_box usable = output.usableArea();
    m_cursor.warpToPreservingFocus(usable.x + (usable.width / 2.0), usable.y + (usable.height / 2.0));
  }

  void Navigation::followWindow(View& view) {
    if (pointerToWindow(&view)) {
      return;
    }
    DesktopOutput* destination = view.currentOutput();
    if (destination != nullptr && destination != m_outputs.preferred()) {
      pointerToOutput(*destination);
    }
  }

  bool Navigation::sceneChanged(bool changed) {
    if (changed && config().input.focus.followsMouseEnabled()) {
      m_cursor.hover().invalidate();
      m_cursor.hover().refocusAfterSceneChange();
    }
    return changed;
  }

  void Navigation::stripScrolled(Workspace& workspace) {
    if (config().input.focus.followsMouseEnabled()) {
      workspace.deferScrollHoverFocus();
      m_cursor.hover().refocusAfterSceneChange();
    }
  }

  Navigation::FocusedWindow Navigation::focusedWindow() {
    View* focused = m_focus.seatWindow();
    if ((!config().input.cursor.followsFocus && !config().input.focus.followsMouseEnabled()) || focused == nullptr) {
      return {};
    }
    View* view = focused->attachment().root();
    if (!view->mapped()) {
      return {};
    }
    return {.view = view, .target = m_cursor.viewTargetBox(*view)};
  }

  // A moved window leaves another window under a stationary pointer unless the pointer follows it.
  void Navigation::follow(const FocusedWindow& before) {
    if (before.view == nullptr || !before.view->mapped()) {
      return;
    }
    const View* focused = m_focus.seatWindow();
    if (focused == nullptr || focused->attachment().root() != before.view) {
      return;
    }
    const wlr_box target = m_cursor.viewTargetBox(*before.view);
    if (wlr_box_equal(&target, &before.target)) {
      return;
    }
    sceneChanged(true);
    pointerToWindow(before.view);
  }

  bool Navigation::followsFocus() const { return config().input.cursor.followsFocus && !m_desktop.overview.active(); }

} // namespace umbriel
