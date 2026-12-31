#include "overview/workspace_background.h"

#include "config/config.h"
#include "overview/preview_metrics.h"
#include "overview/preview_nodes.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <vector>

extern "C" {
#include <wlr/util/transform.h>
}

namespace umbriel {

  namespace {
    // A scene buffer's opaque region is in its destination coordinates, so a scaled copy of a surface needs the
    // surface's region scaled with it. Edges round inward: a pixel the opaque area only partly covers stays
    // see-through.
    void setScaledOpaqueRegion(
        wlr_scene_buffer* buffer, const pixman_region32_t& source, int sourceWidth, int sourceHeight,
        const wlr_fbox& destination
    ) {
      std::vector<pixman_box32_t> boxes;
      if (sourceWidth > 0 && sourceHeight > 0) {
        const double sx = destination.width / sourceWidth;
        const double sy = destination.height / sourceHeight;
        int count = 0;
        const pixman_box32_t* rects = pixman_region32_rectangles(&source, &count);
        boxes.reserve(count);
        for (int index = 0; index < count; ++index) {
          const auto x1 = static_cast<int>(std::ceil(destination.x + rects[index].x1 * sx));
          const auto y1 = static_cast<int>(std::ceil(destination.y + rects[index].y1 * sy));
          const auto x2 = static_cast<int>(std::floor(destination.x + rects[index].x2 * sx));
          const auto y2 = static_cast<int>(std::floor(destination.y + rects[index].y2 * sy));
          if (x2 > x1 && y2 > y1) {
            boxes.push_back({x1, y1, x2, y2});
          }
        }
      }
      // One validation pass: a union per rectangle is quadratic in the client's rectangle count.
      pixman_region32_t scaled;
      pixman_region32_init_rects(&scaled, boxes.data(), static_cast<int>(boxes.size()));
      wlr_scene_buffer_set_opaque_region(buffer, &scaled);
      pixman_region32_fini(&scaled);
    }

    struct CopyPlacement {
      const PreviewMetrics& metrics;
      // The backdrop's box at its own origin, and what the whole desktop covers of it.
      wlr_box local{};
      wlr_fbox wallpaper{};
      int radius = 0;
      bool cover = false;
      float wallpaperOpacity = 1.0F;
      float bottomLayerOpacity = 1.0F;
    };

    void placeCopy(const DesktopMirrors::Copy& copy, const CopyPlacement& placement) {
      const PreviewMetrics& metrics = placement.metrics;
      const wlr_box box = copy.source->box();
      const float opacity = copy.source->bottomLayer ? placement.bottomLayerOpacity : placement.wallpaperOpacity;
      const bool visible = box.width > 0 && box.height > 0 && opacity > 0.0F;
      wlr_scene_buffer_set_opacity(copy.buffer, opacity);
      wlr_scene_node_set_enabled(&copy.buffer->node, visible);
      if (!visible) {
        return;
      }
      setDesktopSamplingReference(copy.buffer, copy.source->buffer(), metrics.projection());
      const double fx = placement.wallpaper.width / metrics.outputBox.width;
      const double fy = placement.wallpaper.height / metrics.outputBox.height;
      const wlr_fbox presented{
          box.x * fx + placement.wallpaper.x, box.y * fy + placement.wallpaper.y, std::max(1.0, box.width * fx),
          std::max(1.0, box.height * fy)
      };
      const bool spansOutput = box.x <= 0
          && box.y <= 0
          && box.x + box.width >= metrics.outputBox.width
          && box.y + box.height >= metrics.outputBox.height;
      // Crop the texture, not the rounded viewport. A transform on an oversized mirror would also transform its integer
      // corner box, moving the arcs relative to the fill and shadow.
      const bool crop = placement.cover && spansOutput;
      const wlr_box destination = crop ? placement.local : roundedPreviewBox(presented);
      const wlr_fbox viewport{0, 0, static_cast<double>(destination.width), static_cast<double>(destination.height)};
      const wlr_surface* surface = copy.source->surface;
      wlr_fbox sourceCrop{};
      if (crop) {
        sourceCrop =
            previewSourceCrop(presented, placement.local, wlr_output_transform_invert(surface->current.transform));
      }
      wlr_scene_buffer_set_sampling_source_crop(copy.buffer, crop ? &sourceCrop : nullptr);
      wlr_scene_node_set_position(&copy.buffer->node, destination.x, destination.y);
      wlr_scene_buffer_set_dest_size(copy.buffer, destination.width, destination.height);
      presentPreviewNode(&copy.buffer->node, destination, crop ? viewport : presented);
      // Lets the scene skip the background beneath a wallpaper that declares itself opaque.
      setScaledOpaqueRegion(copy.buffer, surface->opaque_region, box.width, box.height, crop ? presented : viewport);
      // Only a surface spanning the whole output takes the preview's rounding; a smaller one keeps its own edges.
      wlr_scene_buffer_set_corner_radii(copy.buffer, corner_radii_all(spansOutput ? placement.radius : 0));
      wlr_scene_buffer_set_corner_box(copy.buffer, crop ? &placement.local : nullptr);
    }
  } // namespace

  WorkspaceBackground::WorkspaceBackground(wlr_scene_tree* parent, DesktopMirrors& mirrors)
      : m_mirrors(mirrors), m_tree(wlr_scene_tree_create(parent)) {
    if (m_tree == nullptr) {
      return;
    }
    const float clear[4] = {};
    if (config().appearance.shadow.enabled) {
      m_shadow = wlr_scene_shadow_create(m_tree, 0, 0, 0, 0.0F, clear);
    }
    m_content = wlr_scene_tree_create(m_tree);
    if (m_content == nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
      m_shadow = nullptr;
      return;
    }
    m_fill = wlr_scene_rect_create(m_content, 1, 1, clear);
    m_viewport = &m_mirrors.open(m_content);
  }

  WorkspaceBackground::~WorkspaceBackground() {
    if (m_viewport != nullptr) {
      m_mirrors.close(*m_viewport);
    }
    // The copies go with the tree and drop out of their sources' mirrors.
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  int WorkspaceBackground::radiusAt(double level) {
    return static_cast<int>(std::lround(config().appearance.cornerRadius * level));
  }

  bool WorkspaceBackground::shown() const { return m_tree != nullptr && m_tree->node.enabled; }

  void WorkspaceBackground::hide() {
    if (m_tree != nullptr) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
    }
  }

  void WorkspaceBackground::layout(const PreviewMetrics& metrics, const Placement& placement) {
    if (m_tree == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&m_tree->node, true);
    const wlr_box full = roundedPreviewBox(placement.box);
    const wlr_box local{0, 0, full.width, full.height};
    // The spread inset and strip tiles carry their shadows and frames with them.
    wlr_scene_node* node = placement.cover ? &m_tree->node : &m_content->node;
    wlr_scene_node_set_position(node, full.x, full.y);
    presentPreviewNode(node, full, placement.box);
    layoutShadow(placement, placement.cover ? local : full);
    layoutFill(placement, local);
    if (m_viewport->copies.empty()) {
      return;
    }
    // The preview is the viewport onto the mirrored desktop: a partially anchored surface must not reach into the gap
    // between previews.
    wlr_scene_tree_set_clip(m_content, &local);
    const CopyPlacement copies{
        .metrics = metrics,
        .local = local,
        .wallpaper = placement.cover
            ? spreadWallpaperCover(metrics.projection(), local, placement.box)
            : wlr_fbox{0, 0, static_cast<double>(full.width), static_cast<double>(full.height)},
        .radius = placement.radius,
        .cover = placement.cover,
        .wallpaperOpacity = placement.wallpaperOpacity,
        .bottomLayerOpacity = placement.bottomLayerOpacity,
    };
    for (const DesktopMirrors::Copy& copy : m_viewport->copies) {
      placeCopy(copy, copies);
    }
  }

  void WorkspaceBackground::layoutShadow(const Placement& placement, const wlr_box& anchor) {
    if (m_shadow == nullptr) {
      return;
    }
    const auto& style = config().appearance.shadow;
    const auto color = config().colors.overview.shadow.value_or(config().colors.shadow);
    const auto scaled = [&placement](int value) {
      return static_cast<int>(std::lround(value * placement.shadowScale));
    };
    const int sigma = static_cast<int>(std::ceil(style.softness * placement.shadowScale));
    const int x = sigma - scaled(style.offsetX);
    const int y = sigma - scaled(style.offsetY);
    wlr_scene_node_set_position(&m_shadow->node, anchor.x - x, anchor.y - y);
    wlr_scene_shadow_set_size(m_shadow, anchor.width + sigma * 2, anchor.height + sigma * 2);
    wlr_scene_shadow_set_blur_sigma(m_shadow, static_cast<float>(sigma));
    wlr_scene_shadow_set_corner_radius(m_shadow, placement.radius);
    const float faded[4] = {color[0], color[1], color[2], color[3] * static_cast<float>(placement.level)};
    wlr_scene_shadow_set_color(m_shadow, faded);
    wlr_scene_shadow_set_clipped_region(
        m_shadow,
        clipped_region{
            .area = {x, y, anchor.width, anchor.height},
            .corners = corner_radii_all(placement.radius),
            .inside = false,
        }
    );
  }

  void WorkspaceBackground::layoutFill(const Placement& placement, const wlr_box& local) {
    if (m_fill == nullptr) {
      return;
    }
    const std::array<float, 4> color = premultipliedTint(config().colors.overview.workspaceBackground, placement.level);
    const bool visible = color[3] > 0.001F;
    wlr_scene_node_set_enabled(&m_fill->node, visible);
    if (!visible) {
      return;
    }
    wlr_scene_node_set_position(&m_fill->node, local.x, local.y);
    wlr_scene_rect_set_size(m_fill, local.width, local.height);
    wlr_scene_rect_set_color(m_fill, color.data());
    wlr_scene_rect_set_clipped_region(m_fill, clipped_region_get_default());
    wlr_scene_rect_set_corner_radii(m_fill, corner_radii_all(placement.radius));
  }

} // namespace umbriel
