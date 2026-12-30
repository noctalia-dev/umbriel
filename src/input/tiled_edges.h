#pragma once

#include "input/input_targets.h"

#include <cstdint>
#include <optional>

struct wlr_scene_node;
struct wlr_surface;

namespace umbriel {

  class SceneRoots;
  class View;
  class Workspace;

  // Which edges of a window a resize from a point takes.

  // The resize edges a press point proposes on a tile (0 = none): thirds zones over the presented box intersected with
  // the usable area, minus the edges the layout cannot resize. A deferred grab and a live one share it so they cannot
  // drift apart.
  uint32_t tiledResizeEdges(View* view, double lx, double ly);
  uint32_t floatResizeEdges(View* view, double lx, double ly);
  uint32_t resizeEdgesAt(View* view, double lx, double ly);
  // A press that takes no edge of a plain float resizes it around its center.
  bool resizesFromCenter(const View* view);
  // The pointer does not resize a maximized tile.
  bool maximizedTile(const View* view);
  // A Mod+right click that resized nothing still reveals the focused tile, since a grab focus skips the reveal.
  void revealClickedTile(View* view);

  // The edges between tiles that a plain drag can grab, without the modifier.
  class TiledEdges {
  public:
    struct Hit {
      View* view = nullptr;
      uint32_t edges = 0;
      // The tile on the other side of a single edge, if any.
      View* across = nullptr;
    };

    TiledEdges(InputTargets targets, const SceneRoots& roots) : m_targets(targets), m_roots(roots) {}

    // The tile and edges a drag from a layout point resizes: the point is on a tile's border or the gap beside it,
    // uncovered, at an edge its layout can resize.
    std::optional<Hit> at(double lx, double ly) const;

  private:
    // The topmost things at the point: the window and surface a hit test found, and the scene node drawn there.
    struct Cover {
      const View* view = nullptr;
      wlr_surface* surface = nullptr;
      const wlr_scene_node* node = nullptr;
    };
    std::optional<Hit> onWorkspace(Workspace* workspace, double lx, double ly, const Cover& cover) const;
    // Whether the workspace's tiles own the point or the topmost node is drawn beneath their scene root.
    bool uncovered(const Workspace& workspace, const wlr_scene_node* node) const;

    InputTargets m_targets;
    const SceneRoots& m_roots;
  };

} // namespace umbriel
