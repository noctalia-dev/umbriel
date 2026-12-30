#include "server/session_isolation.h"

#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/output_effects.h"
#include "scene/overlays.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <utility>

namespace umbriel {

  SessionIsolation::SessionIsolation(
      SessionState& state, SceneContext scene, FocusManager& focus, Overview& overview, Overlays& overlays, Hooks hooks
  )
      : m_state(state), m_scene(scene), m_focus(focus), m_overview(overview), m_overlays(overlays),
        m_hooks(std::move(hooks)) {}

  void SessionIsolation::hideForLock() {
    m_focusOutput.clear();
    if (const View* focused = m_focus.seatWindow()) {
      if (const Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
        if (const DesktopOutput* output = workspace->group()->output(); output != nullptr) {
          m_focusOutput = output->wlr()->name;
        }
      }
    }

    // First, so that nothing below puts focus or content back.
    m_state.hide();
    m_scene.effects.setSuspended(true);
    m_scene.effects.applyOutputEffects();
    // While the window under the pointer can still hear that its swipe ended.
    m_hooks.cancelGestures();
    m_overview.forceClose();
    m_overlays.cheatsheet().hide();
    m_hooks.releasePointer();
    m_focus.clearNormalFocus();
    m_hooks.visibilityChanged();
  }

  void SessionIsolation::hideForExit() {
    m_state.hide();
    m_focus.clearNormalFocus();
  }

  void SessionIsolation::reveal() {
    m_state.reveal();
    m_scene.effects.setSuspended(false);
    m_scene.effects.applyOutputEffects();
    for (DesktopOutput* output : m_scene.outputs.all()) {
      if (output->effects().eligible() > 0) {
        output->effects().requestFrame();
      }
    }
    m_hooks.visibilityChanged();
  }

  void SessionIsolation::returnFocus() {
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    const std::string name = std::exchange(m_focusOutput, {});
    m_focus.refocus(name.empty() ? nullptr : m_scene.outputs.named(name));
  }

} // namespace umbriel
