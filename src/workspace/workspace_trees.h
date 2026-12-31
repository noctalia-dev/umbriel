#pragma once

#include <span>
#include <vector>

struct wlr_box;
struct wlr_scene_tree;

namespace umbriel {

  class View;

  // The scene trees a workspace's windows hang under: one root for windows, holding a layer each for tiles and floats,
  // and one for fullscreen windows. Focus raises only within a layer, so a float never falls below a tile.
  class WorkspaceTrees {
  public:
    WorkspaceTrees(wlr_scene_tree* windowRoot, wlr_scene_tree* fullscreenRoot);
    ~WorkspaceTrees();

    WorkspaceTrees(const WorkspaceTrees&) = delete;
    WorkspaceTrees& operator=(const WorkspaceTrees&) = delete;

    wlr_scene_tree* windows() const { return m_windows; }
    wlr_scene_tree* fullscreen() const { return m_fullscreen; }
    // Tiles lend their shadows to this layer under all of them, so a tile never shadows the tile beside it; every other
    // window keeps its own.
    wlr_scene_tree* tileShadows() const { return m_tileShadows; }
    wlr_scene_tree* tiles() const { return m_tiles; }
    // Close and held snapshots of tiles, above the live tiles and below the floating layer.
    wlr_scene_tree* tileSnapshots() const { return m_tileSnapshots; }
    wlr_scene_tree* floating() const { return m_floating; }

    void moveTo(wlr_scene_tree* windowRoot, wlr_scene_tree* fullscreenRoot);
    void setEnabled(bool enabled);
    // Null draws unclipped.
    void setClip(const wlr_box* clip);
    void translate(double x, double y);
    // The floating layer among the fullscreen windows, instead of below all of them.
    bool floatingAmongFullscreen() const;
    void setFloatingAmongFullscreen(bool among);
    void raiseFloating();

  private:
    wlr_scene_tree* m_windows;
    wlr_scene_tree* m_tileShadows;
    wlr_scene_tree* m_tiles;
    wlr_scene_tree* m_tileSnapshots;
    wlr_scene_tree* m_floating;
    wlr_scene_tree* m_fullscreen;
  };

  // `views` from back to front, in the order the scene draws their frames across a workspace's trees.
  std::vector<View*> drawOrder(std::span<View* const> views);

} // namespace umbriel
