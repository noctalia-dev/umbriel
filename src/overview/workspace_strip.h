#pragma once

#include "overview/spread_geometry.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class DesktopMirrors;
  class Workspace;
  class WorkspaceBackground;
  class WorkspaceGroup;
  struct PreviewMetrics;

  // The spread's workspace strip on one output: per workspace a miniature (wallpaper copies plus every window's live
  // copy) over its name.
  class WorkspaceStrip {
  public:
    // Under `parent`, right above `below`.
    WorkspaceStrip(wlr_scene_tree* parent, wlr_scene_node* below, DesktopMirrors& mirrors);
    ~WorkspaceStrip();
    WorkspaceStrip(const WorkspaceStrip&) = delete;
    WorkspaceStrip& operator=(const WorkspaceStrip&) = delete;

    // Null when the scene could not allocate the strip.
    wlr_scene_node* node() const;
    // Holds one tree per card with its miniature copies, above the tile backgrounds and below the hints and labels.
    wlr_scene_tree* miniatures() const { return m_miniatures; }

    // Lays out one tile per workspace of `group`. `level` fades the strip in, and the tile of `target`, where a click
    // or a dragged card lands, is highlighted.
    void layout(
        const PreviewMetrics& metrics, const SpreadStrip& strip, const WorkspaceGroup& group, double level,
        const Workspace* target
    );
    Workspace* workspaceAt(double lx, double ly) const;
    // The miniature of the workspace at `row`, while it shows.
    std::optional<wlr_fbox> thumbOf(size_t row) const;

  private:
    struct Tile {
      Workspace* workspace = nullptr; // refreshed every layout from the output's group
      std::unique_ptr<WorkspaceBackground> background;
      wlr_scene_rect* frame = nullptr;   // active ring, under the thumb
      wlr_scene_rect* hint = nullptr;    // drop-target fill over the miniature
      wlr_scene_buffer* label = nullptr; // name
      wlr_fbox thumb{};
      wlr_fbox box{}; // thumb plus label line, layout coordinates, for hit testing
      // What the label was rendered from.
      std::string labelMarkup;
      int labelMaxWidth = 0;
      double labelScale = 0;
    };
    void resize(size_t count);
    Tile createTile();
    static void destroyTile(Tile& tile);
    static void hideTile(const Tile& tile);
    static void layoutFrame(const Tile& tile, const wlr_box& thumb, int radius, double level, bool marked);
    static void layoutHint(const Tile& tile, const wlr_box& thumb, int radius, double level, bool hovered);
    void renderLabel(Tile& tile, bool active, int maxWidth, double scale);

    DesktopMirrors& m_mirrors;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_miniatures = nullptr;
    std::vector<Tile> m_tiles;
  };

} // namespace umbriel
