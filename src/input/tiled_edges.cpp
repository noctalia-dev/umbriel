#include "input/tiled_edges.h"

#include "focus/hit_test.h"
#include "input/hit_rules.h"
#include "layout/layout.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/node.h"
#include "scene/presentation_coords.h"
#include "scene/scene_roots.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/drop_target.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <vector>

namespace umbriel {

  namespace {
    // How far into a tile its edge can be grabbed, so the edge is easy to hit even with small gaps and borders.
    constexpr int kTiledEdgeInset = 4;

    // A tile maximized by its scrolling column, inside the layout's gaps.
    bool maximizedColumn(const View* view) {
      return view->role().scheduledMaximized()
          && !view->maximize().toEdges()
          && !view->role().scheduledFullscreen()
          && !maximizedTile(view);
    }
  } // namespace

  bool maximizedTile(const View* view) {
    const Workspace* workspace = view->workspace();
    return workspace != nullptr && workspace->layout().maximizedView() == view;
  }

  uint32_t tiledResizeEdges(View* view, double lx, double ly) {
    Workspace* workspace = view->workspace();
    if (workspace == nullptr
        || workspace->group() == nullptr
        || workspace->group()->output() == nullptr
        || maximizedTile(view)) {
      return 0;
    }
    const wlr_box presented = roundedBox(view->motion().presentedBox());
    const wlr_box visible = workspace->usableArea();
    wlr_box reachable{};
    if (!wlr_box_intersection(&reachable, &presented, &visible)) {
      return 0;
    }
    return workspace->layout().sanitizeResizeEdges(view, resizeEdgesForPoint(reachable, lx, ly));
  }

  uint32_t floatResizeEdges(View* view, double lx, double ly) {
    if (view == nullptr || view->sceneTree() == nullptr) {
      return WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM;
    }
    const wlr_box& geo = view->role().geometry();
    const wlr_fbox presented = view->motion().presentedBox();
    const int x = static_cast<int>(std::lround(presented.x)) + geo.x;
    const int y = static_cast<int>(std::lround(presented.y)) + geo.y;
    const wlr_box box{.x = x, .y = y, .width = geo.width, .height = geo.height};
    return resizeEdgesForPoint(box, lx, ly);
  }

  uint32_t resizeEdgesAt(View* view, double lx, double ly) {
    return view->placement().tiled() ? tiledResizeEdges(view, lx, ly) : floatResizeEdges(view, lx, ly);
  }

  bool resizesFromCenter(const View* view) {
    return view->mapped()
        && view->placement().floating()
        && !view->role().scheduledFullscreen()
        && !view->role().currentFullscreen()
        && !view->role().scheduledMaximized()
        && !view->role().currentMaximized()
        && !view->maximize().floatingMaximized()
        && !view->maximize().toEdges();
  }

  void revealClickedTile(View* view) {
    Workspace* workspace = view->workspace();
    if (view->placement().tiled() && workspace != nullptr && workspace->focusedView() == view) {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
    }
  }

  bool TiledEdges::uncovered(const Workspace& workspace, const wlr_scene_node* node) const {
    const wlr_scene_node* root =
        &m_roots.tree(workspace.scratchpad() ? SceneRoot::Scratchpads : SceneRoot::Windows)->node;
    wlr_scene_tree* scene = root->parent;
    if (node == nullptr) {
      return true;
    }
    const View* cover = nullptr;
    for (; node->parent != scene; node = &node->parent->node) {
      if (const SceneNode* tag = sceneNodeFrom(node->parent->node.data);
          cover == nullptr && tag != nullptr && tag->kind == SceneNodeKind::View) {
        cover = static_cast<const View*>(tag);
      }
    }
    if (cover != nullptr && cover->workspace() == &workspace) {
      return cover->placement().tiled()
          && !cover->role().scheduledFullscreen()
          && cover->onActiveWorkspace()
          && !cover->minimize().minimized();
    }
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &scene->children, link) {
      if (child == node || child == root) {
        return child == node && (child != root || cover == nullptr);
      }
    }
    return false;
  }

  std::optional<TiledEdges::Hit>
  TiledEdges::onWorkspace(Workspace* workspace, double lx, double ly, const Cover& cover) const {
    if (workspace == nullptr || !uncovered(*workspace, cover.node)) {
      return std::nullopt;
    }
    const Layout& layout = workspace->layout();
    std::vector<View*> tiles;
    for (const Column& column : layout.columns()) {
      for (View* view : column.views) {
        if (view->onActiveWorkspace()
            && !view->minimize().minimized()
            && !hiddenTab(column, view)
            && !view->layoutCovered()) {
          tiles.push_back(view);
        }
      }
    }
    const auto fixedTiles = std::ranges::stable_partition(tiles, [](const View* view) {
      return !view->role().scheduledMaximized() && !view->role().scheduledFullscreen();
    });
    const size_t resizableCount = tiles.size() - fixedTiles.size();
    std::vector<wlr_box> boxes;
    boxes.reserve(tiles.size());
    for (const View* view : tiles) {
      boxes.push_back(workspace->projection().scrolledTileBox(view));
    }
    const int spacing = workspace->layoutConfig().totalGap;
    auto hit = tileEdgeAt(boxes, spacing, kTiledEdgeInset, lx, ly);
    const std::span<const wlr_box> allBoxes = boxes;
    if (hit && hit->tile >= resizableCount) {
      // The tile across the gap from a maximized or fullscreen one owns all of it.
      hit = tileEdgeAt(allBoxes.first(resizableCount), 2 * spacing, kTiledEdgeInset, lx, ly);
    }
    const auto onScreen = [area = workspace->usableArea()](const wlr_box& box) {
      wlr_box shown{};
      return wlr_box_intersection(&shown, &box, &area);
    };
    if (!hit || !onScreen(boxes[hit->tile])) {
      // With no tile on screen across, a maximized column owns the gap around its window, out to the screen edge.
      // The window keeps its own clicks.
      for (size_t index = resizableCount; index < tiles.size(); ++index) {
        if (!maximizedColumn(tiles[index]) || !onScreen(boxes[index])) {
          continue;
        }
        if (const auto own = tileEdgeAt(allBoxes.subspan(index, 1), 2 * spacing, 0, lx, ly)) {
          hit = TileEdgeHit{.tile = index, .edges = own->edges};
          break;
        }
      }
    }
    if (!hit) {
      return std::nullopt;
    }
    View* view = tiles[hit->tile];
    // A popup or another window on this workspace keeps its clicks, but a scratchpad gap can draw over a window
    // in the ordinary workspace below.
    if (cover.view != nullptr
        && cover.view->workspace() == workspace
        && (cover.view != view || isXdgPopupSurface(cover.surface))) {
      return std::nullopt;
    }
    const uint32_t edges = layout.sanitizeEdgeDragEdges(view, hit->edges);
    if (edges == 0) {
      return std::nullopt;
    }
    const auto across =
        std::has_single_bit(edges) ? tileAcross(boxes, spacing, hit->tile, edges, lx, ly) : std::nullopt;
    return Hit{.view = view, .edges = edges, .across = across ? tiles[*across] : nullptr};
  }

  std::optional<TiledEdges::Hit> TiledEdges::at(double lx, double ly) const {
    const SurfaceHit pointed = m_targets.hitTest.viewAt(lx, ly);
    if (tabBarHitAt(m_targets, lx, ly, pointed)) {
      return std::nullopt;
    }
    const DesktopOutput* output = m_targets.outputs.at(lx, ly);
    double nodeX = 0;
    double nodeY = 0;
    const Cover cover{
        .view = pointed.view,
        .surface = pointed.surface,
        .node = wlr_scene_node_at(&m_roots.scene()->tree.node, lx, ly, &nodeX, &nodeY),
    };
    const ScratchpadManager& scratchpads = m_targets.desktop.scratchpads;
    if (Workspace* workspace = scratchpads.pads().visibleWorkspaceOn(output)) {
      if (workspace->tabs().tabAt(lx, ly)) {
        return std::nullopt;
      }
      if (const auto hit = onWorkspace(workspace, lx, ly, cover)) {
        return hit;
      }
    }
    // A modal scratchpad takes every press on its output, even where its backdrop draws nothing.
    if (scratchpads.pads().modalOn(output)) {
      return std::nullopt;
    }
    const WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
    return onWorkspace(group != nullptr ? group->active() : nullptr, lx, ly, cover);
  }

} // namespace umbriel
