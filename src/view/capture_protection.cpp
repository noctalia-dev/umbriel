#include "view/capture_protection.h"

#include "config/config.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/client_frames.h"
#include "view/registry.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "wlr.h"
#include "workspace/displaced_workspace.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"

#include <functional>
#include <utility>

namespace umbriel {

  CaptureProtection::CaptureProtection(
      ViewRegistry& views, const DesktopOutputs& outputs, const WorkspaceDisplacement& displacement,
      ClientFrames& frames, std::function<void()> changed
  )
      : m_views(views), m_outputs(outputs), m_displacement(displacement), m_frames(frames),
        m_changed(std::move(changed)) {}

  bool CaptureProtection::blocked(const View& view) const {
    bool excluded = false;
    size_t remaining = m_views.all().size();
    const View* owner = &view;
    while (owner != nullptr && remaining > 0) {
      excluded |= owner->capture().ruleBlocked();
      if (const Workspace* workspace = owner->ownWorkspace(); workspace != nullptr) {
        excluded |= workspace->captureBlocked();
      }
      // At the workspace limit, evacuated windows share a native workspace and retain their own origin.
      if (const DisplacedHome* home = m_displacement.homeOf(*owner);
          home != nullptr && !home->layoutProtectionOnly && home->workspaceOrigin) {
        excluded |= home->workspaceOrigin->captureBlocked(config());
      }
      wlr_surface* parent = owner->role().parentSurface();
      owner = parent != nullptr ? View::fromSurface(parent) : nullptr;
      --remaining;
    }
    return excluded || owner != nullptr;
  }

  void CaptureProtection::refresh(const View& changed) {
    if (changed.capture().blocked() == blocked(changed)) {
      return;
    }
    // Resolve complete parent chains independently of reload/registry order.
    for (const auto& view : m_views.all()) {
      // An entry being destroyed is already empty.
      if (view == nullptr) {
        continue;
      }
      const bool excluded = blocked(*view);
      if (excluded == view->capture().blocked()) {
        continue;
      }
      // Allocation failure makes scene captures fail closed, without hiding the local view.
      (void)umbrielfx_scene_node_set_capture_excluded(&view->sceneTree()->node, excluded);
      view->capture().setBlocked(excluded);
    }
    m_changed();
    for (const auto& output : m_outputs.all()) {
      output->scheduleFullFrame();
    }
    m_frames.scheduleSuspensionSync();
  }

} // namespace umbriel
