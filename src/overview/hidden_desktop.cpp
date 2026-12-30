#include "overview/hidden_desktop.h"

#include "core/animated_value.h"
#include "overview/hooks.h"
#include "overview/output_presentation.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "view/registry.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  void HiddenDesktop::settle(const SwipePick& swipe) const {
    for (const DesktopOutput* output : m_scene.outputs.all()) {
      if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output)) {
        group->slide().finish();
        // Settle the visual scroll onto the layout scroll so cards at progress 0 sit exactly where the real windows
        // are.
        if (Workspace* workspace = group->active()) {
          workspace->arrange(false);
        }
      }
    }
    if (swipe.group != nullptr) {
      swipe.group->activate(swipe.target, false);
    }
  }

  void HiddenDesktop::hidePads() {
    m_desktop.scratchpads.hideAll();
    m_scene.roots.liftScratchpadsAboveOverview();
  }

  void HiddenDesktop::presentWindows() const {
    // Cards need their windows' home trees now, so land deferred release re-homes here instead of waiting for the tick.
    for (const auto& view : m_desktop.views.all()) {
      view->drag().flushRehome();
    }
    // Hidden workspaces normally skip scene presentation entirely, but while the overview is active their hidden nodes
    // carry the same position and size state that would be shown if the workspace were active.
    for (const DesktopOutput* output : m_scene.outputs.all()) {
      const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
      for (size_t row = 0; group != nullptr && row < group->workspaceCount(); ++row) {
        if (Workspace* workspace = group->workspaceAt(row)) {
          workspace->arrange(false);
        }
      }
    }
  }

  void HiddenDesktop::hide(bool bottomLayerMirrored) {
    m_hidden = true;
    m_scene.roots.setEnabled(SceneRoot::Windows, false);
    m_scene.roots.setEnabled(SceneRoot::Fullscreen, false);
    m_scene.roots.setEnabled(SceneRoot::Overview, true);
    // Bottom-layer surfaces mirrored into every row step aside the way windows do. The background layer stays: it is
    // the blur source and what shows around the filmstrip.
    if (bottomLayerMirrored) {
      m_scene.roots.setEnabled(SceneRoot::ShellBottom, false);
    }
  }

  void HiddenDesktop::show() {
    if (!std::exchange(m_hidden, false)) {
      return;
    }
    m_scene.roots.setEnabled(SceneRoot::OverviewBlur, false);
    m_scene.roots.setEnabled(SceneRoot::Overview, false);
    m_scene.roots.setEnabled(SceneRoot::Windows, true);
    m_scene.roots.setEnabled(SceneRoot::Fullscreen, true);
    m_scene.roots.setEnabled(SceneRoot::Pinned, true);
    m_scene.roots.setEnabled(SceneRoot::ShellBottom, true);
    // The overview left the pinned windows at whatever its zoom faded them to.
    for (const auto& view : m_desktop.views.all()) {
      view->opacity().setOverviewOpacity(1.0F);
    }
    m_desktop.scratchpads.updateStacking();
  }

  void HiddenDesktop::returnPads() {
    if (std::exchange(m_padsReturn, false)) {
      m_desktop.scratchpads.restoreHidden();
    }
  }

  std::vector<HiddenDesktop::Slide>
  HiddenDesktop::travelling(std::span<const std::unique_ptr<OutputPresentation>> outputs) {
    std::vector<Slide> slides;
    for (const auto& output : outputs) {
      const AnimatedValue& scroll = output->scroll();
      WorkspaceGroup* group = output->group();
      if (group != nullptr && scroll.animating() && scroll.from() != scroll.target()) {
        slides.push_back(
            {.group = group,
             .offset = std::clamp(scroll.current() - scroll.target(), -1.0, 1.0),
             .velocity = scroll.velocity()}
        );
      }
    }
    return slides;
  }

  void HiddenDesktop::resume(std::span<const Slide> slides) const {
    for (const DesktopOutput* output : m_scene.outputs.all()) {
      const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
      if (Workspace* workspace = group != nullptr ? group->active() : nullptr) {
        workspace->markArrange(false);
      }
    }
    for (const Slide& slide : slides) {
      if (slide.group->slide().begin(slide.offset < 0, slide.offset > 0)) {
        slide.group->slide().apply(slide.offset);
        slide.group->slide().settle(0, slide.velocity);
      }
    }
  }

} // namespace umbriel
