#include "workspace/switch_transition.h"

#include "scene/desktop_output.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_trees.h"

namespace umbriel {

  void SwitchTransition::begin() {
    // This workspace's trees start travelling here, and a wait parked under the
    // shared drag tree is outside them: land it while everything still rests.
    for (View* view : m_workspace.allViews()) {
      if (!view->placement().pinned()) {
        view->drag().flushRehome();
      }
    }
    m_active = true;
    const DesktopOutput* output = m_workspace.output();
    const wlr_box clip = output != nullptr ? output->layoutBox() : wlr_box{};
    m_trees.setClip(clip.width > 0 && clip.height > 0 ? &clip : nullptr);
    m_views.clear();
    for (View* view : m_workspace.allViews()) {
      if (!view->placement().pinned()
          && view->mapped()
          && !m_hold.moves(view)
          && (view->sceneTree()->node.enabled || !m_workspace.active())) {
        m_views.push_back(view);
      }
    }
  }

  void SwitchTransition::showViews() {
    for (View* view : m_views) {
      // The drag tree presents this window; revealing it here would put it back
      // under a workspace that just went away.
      if (!m_workspace.active() && !view->dragPresentationOwnsVisibility()) {
        view->setNodeEnabled(true);
      }
    }
  }

  void SwitchTransition::setOffset(double x, double y) {
    m_x = x;
    m_y = y;
    m_trees.translate(x, y);
    for (View* view : m_workspace.allViews()) {
      if (!view->placement().pinned() && view->mapped()) {
        m_workspace.projection().sync(view);
      }
    }
    m_workspace.snapshots().sync();
  }

  void SwitchTransition::end() {
    // Put every view back at its resting position while transition visibility is still active: an inactive workspace
    // deliberately skips presentation sync once the transition is over.
    setOffset(0, 0);
    m_trees.setClip(nullptr);
    m_active = false;
    for (View* view : m_views) {
      view->opacity().setFadeAlpha(1.0F);
    }
    m_views.clear();
    m_workspace.applyVisibility();
    m_workspace.snapshots().sync();
    // setOffset() refreshes visibility and clips, but it does not move tiled scene nodes to their
    // authoritative horizontal strip positions. Reconcile after an interrupted switch so a fullscreen column cannot
    // remain off-screen.
    if (m_workspace.active()) {
      m_workspace.markArrange(false);
    }
  }

} // namespace umbriel
