#include "overview/preview_nodes.h"

#include "core/color.h"
#include "core/log.h"
#include "overview/preview_geometry.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <wlr/util/transform.h>
}

namespace umbriel {

  namespace {
    constexpr Logger kLog("overview");
  } // namespace

  wlr_scene_buffer* sceneBufferFor(wlr_scene_node* node, wlr_surface* surface) {
    if (node->type == WLR_SCENE_NODE_BUFFER) {
      wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
      wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
      return sceneSurface != nullptr && sceneSurface->surface == surface ? buffer : nullptr;
    }
    if (node->type != WLR_SCENE_NODE_TREE) {
      return nullptr;
    }
    wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &tree->children, link) {
      if (wlr_scene_buffer* buffer = sceneBufferFor(child, surface)) {
        return buffer;
      }
    }
    return nullptr;
  }

  void
  setDesktopSamplingReference(wlr_scene_buffer* mirror, wlr_scene_buffer* source, const PreviewProjection& projection) {
    const wlr_box& outputBox = projection.outputBox;
    const double scale = projection.outputScale;
    if (source == nullptr) {
      wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
      return;
    }
    wlr_box logical{};
    wlr_scene_node_coords(&source->node, &logical.x, &logical.y);
    if (source->dst_width > 0 && source->dst_height > 0) {
      logical.width = source->dst_width;
      logical.height = source->dst_height;
    } else {
      if (source->buffer == nullptr) {
        wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
        return;
      }
      logical.width = source->buffer->width;
      logical.height = source->buffer->height;
      wlr_output_transform_coords(source->transform, &logical.width, &logical.height);
    }
    wlr_fbox presented{};
    wlr_scene_node_get_presentation_box(&source->node, &logical, &presented);
    const auto edge = [scale](double value, int origin, int extent, int pixels) {
      return value == origin + extent ? static_cast<double>(pixels) : std::round((value - origin) * scale);
    };
    const double left = std::round((presented.x - outputBox.x) * scale);
    const double top = std::round((presented.y - outputBox.y) * scale);
    const double right = edge(presented.x + presented.width, outputBox.x, outputBox.width, projection.outputPixelWidth);
    const double bottom =
        edge(presented.y + presented.height, outputBox.y, outputBox.height, projection.outputPixelHeight);
    int width = std::max(0, static_cast<int>(right - left));
    int height = std::max(0, static_cast<int>(bottom - top));
    wlr_output_transform_coords(source->transform, &width, &height);
    wlr_scene_buffer_set_sampling_reference_size(mirror, width, height);
  }

  void presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented) {
    if (!wlr_scene_node_set_fractional_transform(
            node, presented.x - box.x, presented.y - box.y, presented.width / box.width, presented.height / box.height
        )) {
      kLog.error("failed to store fractional overview presentation");
    }
  }

  bool rejectPreviewInput(wlr_scene_buffer* /*buffer*/, double* /*sx*/, double* /*sy*/) { return false; }

  void updatePreviewShade(
      wlr_scene_tree* tree, wlr_scene_rect*& shade, const wlr_box& size, fx_corner_radii corners, float alpha
  ) {
    if (alpha <= 0.0F) {
      if (shade != nullptr) {
        wlr_scene_node_set_enabled(&shade->node, false);
      }
      return;
    }
    // Keep the surface visible to the scene even at maximum dimming.
    const std::array<float, 4> color{0.0F, 0.0F, 0.0F, std::min(alpha, 1.0F - 0x1p-24F)};
    if (shade == nullptr) {
      shade = wlr_scene_rect_create(tree, size.width, size.height, color.data());
      if (shade == nullptr) {
        return;
      }
      shade->accepts_input = false;
    }
    wlr_scene_rect_set_size(shade, size.width, size.height);
    wlr_scene_rect_set_color(shade, color.data());
    wlr_scene_rect_set_corner_radii(shade, corners);
    wlr_scene_node_raise_to_top(&shade->node);
    wlr_scene_node_set_enabled(&shade->node, true);
  }

  std::array<float, 4> premultipliedTint(const std::array<float, 4>& base, double opacity) {
    std::array<float, 4> out{};
    premultiplied(out.data(), base, static_cast<float>(std::clamp(opacity, 0.0, 1.0)));
    return out;
  }

} // namespace umbriel
