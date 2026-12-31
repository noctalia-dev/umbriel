#include "overview/workspace_strip.h"

#include "config/config.h"
#include "core/color.h"
#include "overview/preview_metrics.h"
#include "overview/preview_nodes.h"
#include "overview/workspace_background.h"
#include "scene/text_buffer.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace umbriel {

  namespace {
    // Width of the ring around the active workspace's miniature.
    constexpr int kFrameWidth = 3;

    wlr_fbox alignedBox(const PreviewProjection& projection, const SpreadBox& box) {
      return alignPreviewBox(projection, {box.x, box.y, box.width, box.height});
    }

    // Centers the label in its line, on whole output pixels.
    void placeLabel(wlr_scene_buffer* label, const PreviewProjection& projection, const wlr_fbox& line, double level) {
      const double width = label->dst_width;
      const double height = std::min<double>(label->dst_height, line.height);
      const wlr_fbox text = alignPreviewBox(
          projection, {line.x + (line.width - width) / 2, line.y + (line.height - height) / 2, width, height}
      );
      const wlr_box box{
          static_cast<int>(std::lround(text.x)), static_cast<int>(std::lround(text.y)), label->dst_width,
          label->dst_height
      };
      wlr_scene_node_set_position(&label->node, box.x, box.y);
      presentPreviewNode(&label->node, box, text);
      wlr_scene_buffer_set_opacity(label, static_cast<float>(level));
    }
  } // namespace

  WorkspaceStrip::WorkspaceStrip(wlr_scene_tree* parent, wlr_scene_node* below, DesktopMirrors& mirrors)
      : m_mirrors(mirrors), m_tree(wlr_scene_tree_create(parent)) {
    if (m_tree != nullptr) {
      wlr_scene_node_place_above(&m_tree->node, below);
      m_miniatures = wlr_scene_tree_create(m_tree);
    }
  }

  WorkspaceStrip::~WorkspaceStrip() {
    m_tiles.clear();
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  wlr_scene_node* WorkspaceStrip::node() const { return m_tree != nullptr ? &m_tree->node : nullptr; }

  WorkspaceStrip::Tile WorkspaceStrip::createTile() {
    Tile tile;
    tile.background = std::make_unique<WorkspaceBackground>(m_tree, m_mirrors);
    if (wlr_scene_tree* tree = tile.background->tree()) {
      wlr_scene_node_place_below(&tree->node, &m_miniatures->node);
      const float clear[4] = {};
      tile.frame = wlr_scene_rect_create(tree, 1, 1, clear);
      if (tile.frame != nullptr) {
        wlr_scene_node_place_below(&tile.frame->node, &tile.background->content()->node);
      }
      // Created after the miniature tree, so the fill tints the windows too.
      tile.hint = wlr_scene_rect_create(m_tree, 1, 1, clear);
    }
    return tile;
  }

  void WorkspaceStrip::destroyTile(Tile& tile) {
    tile.background.reset();
    if (tile.label != nullptr) {
      wlr_scene_node_destroy(&tile.label->node);
    }
    if (tile.hint != nullptr) {
      wlr_scene_node_destroy(&tile.hint->node);
    }
  }

  void WorkspaceStrip::resize(size_t count) {
    while (m_tiles.size() > count) {
      destroyTile(m_tiles.back());
      m_tiles.pop_back();
    }
    while (m_tiles.size() < count) {
      m_tiles.push_back(createTile());
    }
  }

  void WorkspaceStrip::hideTile(const Tile& tile) {
    tile.background->hide();
    if (tile.label != nullptr) {
      wlr_scene_node_set_enabled(&tile.label->node, false);
    }
    if (tile.hint != nullptr) {
      wlr_scene_node_set_enabled(&tile.hint->node, false);
    }
  }

  void WorkspaceStrip::layout(
      const PreviewMetrics& metrics, const SpreadStrip& strip, const WorkspaceGroup& group, double level,
      const Workspace* target
  ) {
    if (m_miniatures == nullptr) {
      return;
    }
    resize(strip.tiles.size());
    const double scale = std::max(1.0, std::ceil(metrics.outputScale));
    const PreviewProjection projection = metrics.projection();
    for (size_t index = 0; index < m_tiles.size(); ++index) {
      Tile& tile = m_tiles[index];
      const wlr_fbox line = alignedBox(projection, strip.tiles[index].label);
      tile.workspace = group.workspaceAt(index);
      tile.thumb = alignedBox(projection, strip.tiles[index].thumb);
      tile.box = {tile.thumb.x, tile.thumb.y, tile.thumb.width, line.y + line.height - tile.thumb.y};
      if (level <= 0.01 || tile.workspace == nullptr || tile.background->tree() == nullptr) {
        hideTile(tile);
        continue;
      }
      const double zoom = tile.thumb.width / metrics.outputBox.width;
      const int radius = static_cast<int>(std::lround(WorkspaceBackground::radiusAt(level) * zoom));
      tile.background->layout(
          metrics,
          {.box = tile.thumb,
           .radius = radius,
           .level = level,
           .cover = true,
           .shadowScale = zoom,
           .wallpaperOpacity = static_cast<float>(level),
           .bottomLayerOpacity = config().overview.workspaceWallpaper ? static_cast<float>(level) : 0.0F}
      );
      const wlr_box thumb = roundedPreviewBox(tile.thumb);
      const bool active = group.active() == tile.workspace;
      // The active workspace takes the focused border only when the grid shows that workspace alone; otherwise its
      // bold name is enough.
      layoutFrame(tile, thumb, radius, level, active && !config().overview.spread.allWorkspaces);
      layoutHint(tile, thumb, radius, level, tile.workspace == target);

      renderLabel(tile, active, std::max(1, static_cast<int>(std::floor(line.width))), scale);
      if (tile.label != nullptr) {
        // Identical label slots can differ by one physical pixel after alignment.
        const bool fits = tile.label->dst_width > 0
            && tile.label->dst_height > 0
            && tile.label->dst_height <= strip.tiles[index].label.height;
        wlr_scene_node_set_enabled(&tile.label->node, fits);
        if (fits) {
          placeLabel(tile.label, projection, line, level);
        }
      }
    }
  }

  void WorkspaceStrip::layoutFrame(const Tile& tile, const wlr_box& thumb, int radius, double level, bool marked) {
    if (tile.frame == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&tile.frame->node, marked);
    if (!marked) {
      return;
    }
    const std::array<float, 4> color = premultipliedTint(config().colors.border.focused, level);
    wlr_scene_rect_set_color(tile.frame, color.data());
    // A ring: the rect skips the thumb itself, so a translucent fill does not take on its color.
    wlr_scene_node_set_position(&tile.frame->node, -kFrameWidth, -kFrameWidth);
    wlr_scene_rect_set_size(tile.frame, thumb.width + 2 * kFrameWidth, thumb.height + 2 * kFrameWidth);
    wlr_scene_rect_set_corner_radius(tile.frame, radius + kFrameWidth);
    wlr_scene_rect_set_clipped_region(
        tile.frame,
        clipped_region{
            .area = {kFrameWidth, kFrameWidth, thumb.width, thumb.height},
            .corners = corner_radii_all(radius),
            .inside = false,
        }
    );
  }

  void WorkspaceStrip::layoutHint(const Tile& tile, const wlr_box& thumb, int radius, double level, bool hovered) {
    if (tile.hint == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&tile.hint->node, hovered);
    if (!hovered) {
      return;
    }
    // Filled like the workspace overview's insert hint.
    const std::array<float, 4> color = premultipliedTint(config().colors.insertHint, level);
    wlr_scene_node_set_position(&tile.hint->node, thumb.x, thumb.y);
    wlr_scene_rect_set_size(tile.hint, thumb.width, thumb.height);
    presentPreviewNode(&tile.hint->node, thumb, tile.thumb);
    wlr_scene_rect_set_color(tile.hint, color.data());
    wlr_scene_rect_set_corner_radius(tile.hint, radius);
  }

  void WorkspaceStrip::renderLabel(Tile& tile, bool active, int maxWidth, double scale) {
    const std::string& name = tile.workspace->name();
    const std::string markup = std::format(
        "<span foreground='{}'{}>{}</span>", rgbaHex(config().colors.textPrimary), active ? " weight='bold'" : "",
        escapeMarkup(name.empty() ? std::to_string(tile.workspace->index() + 1) : name)
    );
    if (markup == tile.labelMarkup && maxWidth == tile.labelMaxWidth && scale == tile.labelScale) {
      return;
    }
    TextBufferResult rendered = renderTextBuffer({
        .markup = markup,
        .font = config().appearance.titleBar.font,
        .maxWidth = maxWidth,
        .padding = 0,
        .scale = scale,
        .ellipsize = true,
        .bgA = 0.0,
    });
    if (rendered.buffer == nullptr) {
      return;
    }
    if (tile.label == nullptr) {
      tile.label = wlr_scene_buffer_create(m_tree, rendered.buffer);
      if (tile.label != nullptr) {
        tile.label->point_accepts_input = rejectPreviewInput;
      }
    } else {
      wlr_scene_buffer_set_buffer(tile.label, rendered.buffer);
    }
    wlr_buffer_drop(rendered.buffer);
    if (tile.label != nullptr) {
      wlr_scene_buffer_set_dest_size(tile.label, rendered.logicalWidth, rendered.logicalHeight);
    }
    tile.labelMarkup = markup;
    tile.labelMaxWidth = maxWidth;
    tile.labelScale = scale;
  }

  Workspace* WorkspaceStrip::workspaceAt(double lx, double ly) const {
    const auto tile = std::ranges::find_if(m_tiles, [lx, ly](const Tile& candidate) {
      return candidate.workspace != nullptr && candidate.background->shown() && boxContains(candidate.box, lx, ly);
    });
    return tile != m_tiles.end() ? tile->workspace : nullptr;
  }

  std::optional<wlr_fbox> WorkspaceStrip::thumbOf(size_t row) const {
    if (row >= m_tiles.size() || !m_tiles[row].background->shown()) {
      return std::nullopt;
    }
    return m_tiles[row].thumb;
  }

} // namespace umbriel
