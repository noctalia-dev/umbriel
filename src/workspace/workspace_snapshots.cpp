#include "workspace/workspace_snapshots.h"

#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/scene_roots.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_trees.h"

#include <utility>

namespace umbriel {

  void WorkspaceSnapshots::track(CloseSnapshotId id, const wlr_box& outputBox, bool tiled) {
    // A pad snapshot already lives in the pad's tree (View::captureSnapshot).
    const bool inTree = tiled && !m_workspace.scratchpad() && m_workspace.attached();
    if (CloseSnapshot* snapshot = m_snapshots.find(id); inTree && snapshot != nullptr) {
      snapshot->reparent(m_trees.tileSnapshots());
    }
    // The snapshot already froze this slide with the view's own correction.
    // Later presentations replace only the workspace's contribution.
    m_tracked.push_back({
        .id = id,
        .canvas = outputBox,
        .inTree = inTree,
        .capturedSlideX = m_workspace.transition().x(),
        .capturedSlideY = m_workspace.transition().y(),
    });
    sync();
  }

  void WorkspaceSnapshots::sync() {
    if (!m_workspace.attached()) {
      return;
    }
    std::erase_if(m_tracked, [this](const Tracked& tracked) { return m_snapshots.find(tracked.id) == nullptr; });

    bool visible = m_workspace.active() || m_workspace.transition().active();
    float fade = 1.0F;
    if (m_workspace.scratchpad()) {
      // A pad workspace stays active; its snapshots follow the owning pad's own visibility fade instead.
      fade = m_scratchpads.pads().fadeFor(&m_workspace);
      visible = fade > 0.001F;
    }
    for (const Tracked& tracked : m_tracked) {
      CloseSnapshot* snapshot = m_snapshots.find(tracked.id);
      const double slideX = tracked.inTree ? 0.0 : m_workspace.transition().x();
      const double slideY = tracked.inTree ? 0.0 : m_workspace.transition().y();
      snapshot->present(
          tracked.canvas.x, tracked.canvas.y, visible, slideX - tracked.capturedSlideX, slideY - tracked.capturedSlideY
      );
      if (m_workspace.scratchpad()) {
        snapshot->setPadFade(fade);
      }
    }
  }

  void WorkspaceSnapshots::discard() {
    if (m_workspace.attached()) {
      // A snapshot in this workspace's tree moves out before the tree is destroyed, so its owner can still reap it
      // without destroying its node twice.
      for (const Tracked& tracked : m_tracked) {
        CloseSnapshot* snapshot = m_snapshots.find(tracked.id);
        if (snapshot == nullptr) {
          continue;
        }
        if (m_workspace.scratchpad()) {
          snapshot->reparent(m_roots.tree(SceneRoot::Scratchpads));
        } else if (tracked.inTree) {
          snapshot->reparent(m_workspace.output()->viewRoot());
        }
        // Keep the animation object alive until the normal post-tick reap. Destroying it while a WorkspaceGroup
        // animation tick is iterating the snapshots would invalidate that iteration.
        snapshot->present(tracked.canvas.x, tracked.canvas.y, false);
      }
    }
    m_tracked.clear();
  }

  void WorkspaceSnapshots::hold(CloseSnapshotId id) {
    // The capture decided held versus animated, so only a held snapshot joins the list: releasing a rule-enabled
    // close here would cut its animation short.
    if (const CloseSnapshot* snapshot = m_workspace.attached() ? m_snapshots.find(id) : nullptr;
        snapshot != nullptr && snapshot->held()) {
      m_held.push_back(id);
    }
  }

  void WorkspaceSnapshots::releaseHeld() {
    for (const CloseSnapshotId id : std::exchange(m_held, {})) {
      if (CloseSnapshot* snapshot = m_snapshots.find(id)) {
        snapshot->release();
      }
    }
  }

} // namespace umbriel
