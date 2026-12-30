#pragma once

#include <optional>
#include <span>
#include <vector>

struct wlr_scene_node;
struct wlr_scene_tree;

namespace umbriel {

  class PointerHold;
  class SceneRoots;
  class View;
  class ViewRegistry;

  // Which tree a window's frame hangs in and what it draws above. The only code that moves a frame between trees.
  class SceneStacking {
  public:
    SceneStacking(View& view, SceneRoots& roots, ViewRegistry& views, const PointerHold& hold);

    SceneStacking(const SceneStacking&) = delete;
    SceneStacking& operator=(const SceneStacking&) = delete;

    // The tree the window rests in: its workspace's, or a pinned or scratchpad one.
    wlr_scene_tree* homeTree() const;
    // Lifts the window, its transient children and the frame they are attached to.
    void raise();
    // Ends with the result of raise() on each view in turn, the last on top, without passing a frame above one it
    // ends below.
    static void raiseInOrder(std::span<View* const> views);
    // The only way to move the frame to another tree: a tile's shadow joins the workspace's tile shadow layer, and
    // any other window's shadow stays in the frame.
    void setParent(wlr_scene_tree* parent);
    // Moves the frame of a dialog that is no longer attached out of its parent's.
    void leaveParentFrame();
    // Re-homes this node under the tree its transient parent now lives in. Returns true when the move changed the
    // view's presentation tree, so the caller re-homes the subtree and collapses the drag elevation.
    bool syncTransientParent();

  private:
    // Lend the shadow to the workspace's tile shadow layer while the frame is in the tiled layer, or take it back.
    void syncShadowPool();
    // True while another view rests under the drag tree.
    bool dragTreeOccupied() const;
    // The one reparent policy: waits out a displaced sheet, moves the node with its shadow and X11 state, and returns
    // whether the move entered or left a presentation tree (the drag tree or a pinned root), so the caller re-homes
    // the transient subtree. The caller owns that subtree.
    bool applyParent(wlr_scene_tree* parent);
    // True while this node rests under the server's pinned tree, which every output's pinned root hangs from.
    bool underPinnedRoot() const;
    // The parent whose landing or unpin re-homes this view: the transient parent when the chain holds, else the
    // declared parent while a drag or pinned presentation carries it across a workspace change.
    View* rehomeParent() const;
    // Lowers the drag tree under its icons once no drag-presented view is left in it.
    void demoteDragTreeIfIdle();
    // Appends the frames a raise of this transient tree lifts, in the order it lifts them.
    void collectTransientTree(std::vector<wlr_scene_node*>& frames);
    // The one transient walk: re-homes each node, and appends it when `frames` is given. An attached dialog's subtree
    // is skipped, because its parent's own frame already carries it.
    void walkTransientTree(std::vector<wlr_scene_node*>* frames, int depth);

    View& m_view;
    SceneRoots& m_roots;
    ViewRegistry& m_views;
    const PointerHold& m_hold;
  };

} // namespace umbriel
