#include "focus/hit_test.h"

#include "core/session_state.h"
#include "layer/layer_surface.h"
#include "scene/desktop_outputs.h"
#include "scene/node.h"
#include "scene/ssd_frame.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"

namespace umbriel {

  HitTest::HitTest(
      wlr_scene* scene, const SessionState& state, const DesktopOutputs& outputs, const ScratchpadManager& scratchpads,
      const PointerHold& hold
  )
      : m_scene(scene), m_state(state), m_outputs(outputs), m_scratchpads(scratchpads), m_hold(hold) {}

  SceneHit HitTest::sceneHitAt(double lx, double ly) const {
    SceneHit hit{.lx = lx, .ly = ly};
    // Data-device hit testing and motion reach the surface beneath a carried toplevel.
    const View* carried = m_hold.toplevelDrag();
    hit.node = wlr_scene_node_at_excluding(
        &m_scene->tree.node, lx, ly, &hit.sx, &hit.sy, carried != nullptr ? &carried->sceneTree()->node : nullptr
    );
    return hit;
  }

  bool HitTest::behindModalScratchpad(const View* view, const SceneHit& hit) const {
    return !view->placement().pinned()
        && !m_scratchpads.contains(view)
        && m_scratchpads.pads().modalOn(m_outputs.at(hit.lx, hit.ly));
  }

  std::optional<SsdFrameHit> HitTest::ssdFrameAt(const SceneHit& hit) const {
    if (m_state.hidden()) {
      return std::nullopt;
    }
    wlr_scene_node* node = hit.node;
    if (node == nullptr) {
      return std::nullopt;
    }
    for (wlr_scene_tree* tree = node->parent; tree != nullptr; tree = tree->node.parent) {
      SceneNode* tag = sceneNodeFrom(tree->node.data);
      if (tag == nullptr) {
        continue;
      }
      if (tag->kind != SceneNodeKind::View) {
        return std::nullopt;
      }
      auto* view = static_cast<View*>(tag);
      if (!view->mapped()
          || view->minimize().minimized()
          || (!view->placement().pinned() && !view->onActiveWorkspace())
          || view->chrome().ssdFrame() == nullptr
          || !view->chrome().ssdFrame()->contains(node)) {
        return std::nullopt;
      }
      if (behindModalScratchpad(view, hit)) {
        return std::nullopt;
      }
      const auto point = view->chrome().pointAt(hit.lx, hit.ly);
      if (point.part == SsdFramePart::None) {
        return std::nullopt;
      }
      return SsdFrameHit{view, point.part, point.edges};
    }
    return std::nullopt;
  }

  SurfaceHit HitTest::viewAt(const SceneHit& hit) const {
    if (hit.node == nullptr) {
      return {};
    }
    const SurfaceHit bare{.sx = hit.sx, .sy = hit.sy};
    if (hit.node->type != WLR_SCENE_NODE_BUFFER) {
      return bare;
    }
    wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(hit.node));
    if (sceneSurface == nullptr) {
      return bare;
    }

    SurfaceHit found = bare;
    found.surface = sceneSurface->surface;
    wlr_scene_tree* tree = hit.node->parent;
    SceneNode* sceneNode = nullptr;
    while (tree != nullptr && (sceneNode = sceneNodeFrom(tree->node.data)) == nullptr) {
      tree = tree->node.parent;
    }
    if (sceneNode == nullptr || sceneNode->kind == SceneNodeKind::LockSurface) {
      return found;
    }
    if (m_state.hidden()) {
      return bare;
    }
    if (sceneNode->kind == SceneNodeKind::LayerSurface) {
      found.layer = static_cast<LayerSurface*>(sceneNode);
      return found;
    }
    auto* view = static_cast<View*>(sceneNode);
    // Workspace transitions, scratchpad fade-outs, and minimize fades keep a hidden view's scene enabled until the
    // animation finishes. They are visual snapshots, not interactive windows.
    if (view->minimize().minimized()
        || (!view->placement().pinned() && !view->onActiveWorkspace())
        || behindModalScratchpad(view, hit)) {
      return bare;
    }
    // A window with a dialog attached gets no pointer, the way it gets no keyboard. The view is still reported so a
    // press on it focuses the dialog and a Mod-drag moves it.
    if (view->attachment().blocked()) {
      found.surface = nullptr;
    }
    found.view = view;
    return found;
  }

} // namespace umbriel
