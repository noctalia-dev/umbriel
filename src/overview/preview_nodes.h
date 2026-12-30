#pragma once

#include <array>

extern "C" {
#include <umbrielfx/types/fx/clipped_region.h>
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  struct PreviewProjection;

  // The scene buffer that shows `surface` somewhere under `node`, or null.
  wlr_scene_buffer* sceneBufferFor(wlr_scene_node* node, wlr_surface* surface);
  // Samples `mirror` like the pixels `source` covers on the desktop, so a preview at rest matches the real window.
  void
  setDesktopSamplingReference(wlr_scene_buffer* mirror, wlr_scene_buffer* source, const PreviewProjection& projection);
  // Shows a node laid out in the integer `box` at the fractional `presented` box.
  void presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented);

  // Previews are pure output: hit testing runs off the overview's own boxes, so scene input must never land on them
  // (the desktop hit test then sees layer surfaces only).
  bool rejectPreviewInput(wlr_scene_buffer* buffer, double* sx, double* sy);

  // Shows `shade` as a black rect of `alpha` on top of `tree`, creating it on first use; hides it at zero alpha.
  void updatePreviewShade(
      wlr_scene_tree* tree, wlr_scene_rect*& shade, const wlr_box& size, fx_corner_radii corners, float alpha
  );

  // wlr_scene_rect colors are premultiplied; straight alpha renders as an over-bright wash (core/color.h). `opacity`
  // is clamped, since overshooting curves push the overview progress past [0, 1].
  std::array<float, 4> premultipliedTint(const std::array<float, 4>& base, double opacity);

  inline bool boxContains(const wlr_box& box, double x, double y) {
    return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
  }
  inline bool boxContains(const wlr_fbox& box, double x, double y) {
    return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
  }

} // namespace umbriel
