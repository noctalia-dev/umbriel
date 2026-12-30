#include "view/scene_stacking.h"

#include "scene/desktop_output.h"
#include "scene/scene_roots.h"
#include "view/pointer_hold.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cassert>
#include <ranges>
#include <span>
#include <vector>

namespace umbriel {

  SceneStacking::SceneStacking(View& view, SceneRoots& roots, ViewRegistry& views, const PointerHold& hold)
      : m_view(view), m_roots(roots), m_views(views), m_hold(hold) {}

  void SceneStacking::raise() {
    View* self = &m_view;
    raiseInOrder(std::span(&self, 1));
  }

  void SceneStacking::raiseInOrder(std::span<View* const> views) {
    std::vector<wlr_scene_node*> frames;
    for (View* view : views) {
      View* root = view;
      for (int depth = 0; depth < 16; ++depth) {
        View* parent = root->attachment().transientParent();
        if (parent == nullptr) {
          break;
        }
        root = parent;
      }
      root->stacking().collectTransientTree(frames);
    }
    // Raising each frame in turn would briefly lift a window over the ones it ends below. Xwayland mirrors every
    // restack, so the X11 window under the pointer would receive crossing events, and a client can end the drag its
    // press started. Only a frame's last raise decides its place, so frames are placed from the top down instead: each
    // one moves only past frames that end below it, and frames already in order stay put.
    std::vector<wlr_scene_node*> placed;
    for (wlr_scene_node* frame : std::views::reverse(frames)) {
      if (std::ranges::contains(placed, frame)) {
        continue;
      }
      // Placement runs downward, so the sibling placed last is the lowest one placed so far.
      const auto above = std::ranges::find(placed.rbegin(), placed.rend(), frame->parent, &wlr_scene_node::parent);
      if (above != placed.rend()) {
        wlr_scene_node_place_below(frame, *above);
      } else {
        wlr_scene_node_raise_to_top(frame);
      }
      placed.push_back(frame);
    }
    for (View* view : views) {
      if (Workspace* home = view->workspace()) {
        home->floating().raiseLayer();
      }
    }
  }

  void SceneStacking::leaveParentFrame() {
    wlr_scene_node_reparent(&m_view.sceneTree()->node, m_roots.tree(SceneRoot::Windows));
  }

  bool SceneStacking::syncTransientParent() {
    if (!m_view.mapped()
        || m_view.ownWorkspace() == nullptr
        || m_view.placement().ownPinned()
        || m_hold.moves(&m_view)) {
      return false;
    }
    // A view the live drag presents stays where the drag put it. A focus change re-syncs the previous focus, which
    // would otherwise pull a riding dialog out of the drag tree and into the workspace it was carried out of, where a
    // switch clips it away mid-settle. Once the spring settles the subtree belongs to its home tree again.
    if (m_view.sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag) && m_view.dragPresentationOwnsVisibility()) {
      return false;
    }

    wlr_scene_tree* target = homeTree();
    View* parent = m_view.attachment().transientParent();
    if (parent != nullptr) {
      wlr_scene_tree* parentTree = parent->sceneTree()->node.parent;
      DesktopOutput* output = m_view.currentOutput();
      const bool inRaisedFloatingLayer = !m_view.placement().tiled()
          && !m_view.role().scheduledFullscreen()
          && m_view.ownWorkspace()->floating().layerRaised();
      const bool parentElevated = parentTree == m_roots.tree(SceneRoot::Drag)
          || (parentTree == m_view.ownWorkspace()->fullscreenTree() && !inRaisedFloatingLayer)
          || (output != nullptr && parentTree == output->pinnedRoot());
      if (parentElevated) {
        target = parentTree;
      }
    }

    if (m_view.sceneTree()->node.parent == target) {
      return false;
    }
    const bool changedPresentation = applyParent(target);
    // A view re-homed into a workspace that is not presenting must not keep
    // drawing from the presentation it just left (an unpinned dialog, say).
    if (m_view.sceneTree()->node.parent == homeTree()
        && !m_view.ownWorkspace()->active()
        && !m_view.ownWorkspace()->transition().active()
        && !m_view.dragPresentationOwnsVisibility()) {
      m_view.setNodeEnabled(false);
    }
    return changedPresentation;
  }

  void SceneStacking::collectTransientTree(std::vector<wlr_scene_node*>& frames) { walkTransientTree(&frames, 0); }

  void SceneStacking::walkTransientTree(std::vector<wlr_scene_node*>* frames, int depth) {
    // The re-home walk carries no visit record, so bound it like shellParent(): a declared-parent cycle stops at
    // kMaxTransientDepth instead of recursing forever.
    constexpr int kMaxTransientDepth = 16;
    if (frames == nullptr && depth >= kMaxTransientDepth) {
      return;
    }
    // An attached dialog stacks inside its parent's frame, which its parent's own raise already carried. Only the
    // raise stops there: the re-home still reaches an attached dialog, because the parent's frame can travel between
    // trees without it.
    if (frames != nullptr
        && (m_view.attachment().attached() || std::ranges::contains(*frames, &m_view.sceneTree()->node))) {
      return;
    }
    syncTransientParent();
    if (frames != nullptr) {
      frames->push_back(&m_view.sceneTree()->node);
    }

    const auto views = m_views.all();
    for (const auto& view : std::views::reverse(views)) {
      View* child = view.get();
      // Shutdown can restack while views are destroyed, leaving cleared registry entries behind.
      if (child != nullptr && child != &m_view && child->stacking().rehomeParent() == &m_view) {
        child->stacking().walkTransientTree(frames, depth + 1);
      }
    }
  }

  bool SceneStacking::underPinnedRoot() const {
    if (m_view.sceneTree() == nullptr || m_roots.tree(SceneRoot::Pinned) == nullptr) {
      return false;
    }
    for (const wlr_scene_node* node = &m_view.sceneTree()->node; node != nullptr;
         node = node->parent != nullptr ? &node->parent->node : nullptr) {
      if (node == &m_roots.tree(SceneRoot::Pinned)->node) {
        return true;
      }
    }
    return false;
  }

  View* SceneStacking::rehomeParent() const {
    if (View* parent = m_view.attachment().transientParent()) {
      return parent;
    }
    // A workspace change can move a dragged parent away from a rider without ending
    // the sequence. The declared parent still anchors the subtree while it rests in
    // the drag tree, so the landing carries the rider out of it. The drag tree is
    // the only presentation that outlives the workspace change: a pinned parent
    // stays put, and the rider hides with the workspace it belongs to.
    if (m_view.sceneTree() == nullptr) {
      return nullptr;
    }
    const bool presented = m_view.sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag);
    return presented ? m_view.attachment().shellParent() : nullptr;
  }

  void SceneStacking::setParent(wlr_scene_tree* parent) {
    // A move between presentation trees (the drag tree, a pinned root) re-homes the transient subtree; an ordinary
    // re-parent leaves it alone.
    if (!applyParent(parent)) {
      return;
    }
    // Transient children carried by this presentation follow it; the elevation is re-checked once, after the whole
    // subtree has moved, so a child that left the drag tree collapses the elevation only when it was the last one in.
    walkTransientTree(nullptr, 0);
    demoteDragTreeIfIdle();
  }

  bool SceneStacking::applyParent(wlr_scene_tree* parent) {
    // A released sheet stays displaced past its home tree's clip while the spring settles, so the release's re-homes
    // wait for it; a later state change (fullscreen, pin, scratchpad) applies immediately and drops the wait.
    // closeReleaseRehomeWindow() ends the release's say over where the view rests. A tile returns to its tiled layer
    // at once instead, so floating windows stay above it while it settles (drag/tiled_release_stacking).
    const bool returningToTiles = m_view.ownWorkspace() != nullptr && parent == m_view.ownWorkspace()->viewLayer(true);
    const bool waitingForThisTree =
        m_view.drag().pendingHomeParent() != nullptr && m_view.drag().pendingHomeParent() == parent;
    const bool displacedInDragTree = parent != m_roots.tree(SceneRoot::Drag)
        && m_view.sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag)
        && m_view.drag().displaced();
    if (!returningToTiles && displacedInDragTree && (m_view.drag().releaseRehomeArmed() || waitingForThisTree)) {
      if (m_view.drag().releaseRehomeArmed()) {
        m_view.drag().deferRehome(parent);
      }
      return false;
    }
    const wlr_scene_tree* oldParent = m_view.sceneTree()->node.parent;
    const bool wasPresented = oldParent == m_roots.tree(SceneRoot::Drag) || underPinnedRoot();
    m_view.drag().cancelRehome();

    wlr_scene_node_reparent(&m_view.sceneTree()->node, parent);
    syncShadowPool();
    // Another parent can put the window elsewhere in layout coordinates.
    if (m_view.mapped() && !m_view.attachment().attached()) {
      m_view.role().placementChanged();
    }
    const wlr_scene_tree* newParent = m_view.sceneTree()->node.parent;
    const bool isPresented = newParent == m_roots.tree(SceneRoot::Drag) || underPinnedRoot();
    // A different presentation tree (the drag tree to a pinned root, say) is a move too, even though the view stays
    // presented; the caller must re-home the subtree.
    return newParent != oldParent && (wasPresented || isPresented);
  }

  void SceneStacking::demoteDragTreeIfIdle() {
    // Entering the presentation calls this while the view still rests in the drag tree; its own occupancy is excluded
    // below, so demoting here would undo the raise the drag just applied.
    if (m_view.sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag)) {
      return;
    }
    // The elevation serves the whole drag presentation, not just the departing view: a settling release or an
    // unmapping rider must not demote a drag still in progress. It drops when the last drag-presented view leaves.
    if (!dragTreeOccupied()) {
      m_roots.settleDrag();
    }
  }

  bool SceneStacking::dragTreeOccupied() const {
    return std::ranges::any_of(m_views.all(), [this](const auto& other) {
      // Registry removal precedes node teardown on every path; assert it so a
      // reordering fails here instead of reading a dead node.
      assert(other == nullptr || other->sceneTree() != nullptr);
      return other != nullptr
          && other.get() != &m_view
          && other->sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag);
    });
  }

  void SceneStacking::syncShadowPool() {
    wlr_scene_tree* pool =
        m_view.ownWorkspace() != nullptr && m_view.sceneTree()->node.parent == m_view.ownWorkspace()->viewLayer(true)
        ? m_view.ownWorkspace()->tileShadowLayer()
        : nullptr;
    m_view.chrome().decoration().poolShadow(
        m_view.sceneTree(), pool, m_view.motion().layoutX(), m_view.motion().layoutY(), m_view.sceneTree()->node.enabled
    );
    m_view.motion().syncFractional();
  }

  wlr_scene_tree* SceneStacking::homeTree() const {
    if (m_view.attachment().parent() != nullptr) {
      return m_view.attachment().parent()->attachment().tree();
    }
    const bool fs = m_view.role().scheduledFullscreen();
    if (m_view.ownWorkspace() != nullptr) {
      return fs || m_view.ownWorkspace()->floating().lifts(&m_view)
          ? m_view.ownWorkspace()->fullscreenTree()
          : m_view.ownWorkspace()->viewLayer(m_view.placement().tiled());
    }
    return fs ? m_roots.tree(SceneRoot::Fullscreen) : m_roots.tree(SceneRoot::Windows);
  }

} // namespace umbriel
