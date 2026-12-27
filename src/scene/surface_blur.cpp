#include "scene/surface_blur.h"

#include "config/config.h"
#include "scene/effect_registry.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}
// clang-format off
#include <algorithm>
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include <pixman.h>
#include <vector>

namespace umbriel {

  namespace {

    wlr_scene_buffer* findSurfaceBuffer(wlr_scene_node& root, wlr_surface* surface) {
      struct Lookup {
        wlr_surface* surface;
        wlr_scene_buffer* buffer = nullptr;
      } lookup{surface};

      wlr_scene_node_for_each_buffer(
          &root,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
            auto* lookup = static_cast<Lookup*>(data);
            if (lookup->buffer != nullptr) {
              return;
            }
            wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
            if (sceneSurface != nullptr && sceneSurface->surface == lookup->surface) {
              lookup->buffer = buffer;
            }
          },
          &lookup
      );
      return lookup.buffer;
    }

  } // namespace

  bool SurfaceBlurOptions::honorsClientRequests() const {
    return clientRequests.value_or(config().appearance.blur.clientRequests);
  }

  bool surfaceTransparent(wlr_surface* surface, const wlr_box& surfaceBox) {
    const pixman_box32_t box = {
        surfaceBox.x, surfaceBox.y, surfaceBox.x + surfaceBox.width, surfaceBox.y + surfaceBox.height
    };
    return pixman_region32_contains_rectangle(&surface->opaque_region, &box) != PIXMAN_REGION_IN;
  }

  void mapBlurRegionToNode(
      const pixman_region32_t& region, const wlr_box& surfaceBox, int nodeWidth, int nodeHeight, pixman_region32_t* out
  ) {
    if (surfaceBox.width <= 0 || surfaceBox.height <= 0 || nodeWidth <= 0 || nodeHeight <= 0) {
      return;
    }
    const double scaleX = static_cast<double>(nodeWidth) / surfaceBox.width;
    const double scaleY = static_cast<double>(nodeHeight) / surfaceBox.height;
    // A surface-local point is relative to the surface box, whose origin the scene helper puts at the node origin;
    // subtract it before scaling. Clamping before the conversion keeps a wild client coordinate out of int range.
    const auto mappedX = [&](int x) {
      return std::clamp((static_cast<double>(x) - surfaceBox.x) * scaleX, 0.0, static_cast<double>(nodeWidth));
    };
    const auto mappedY = [&](int y) {
      return std::clamp((static_cast<double>(y) - surfaceBox.y) * scaleY, 0.0, static_cast<double>(nodeHeight));
    };
    int rectCount = 0;
    const pixman_box32_t* rects = pixman_region32_rectangles(const_cast<pixman_region32_t*>(&region), &rectCount);
    std::vector<pixman_box32_t> boxes;
    boxes.reserve(rectCount);
    for (int i = 0; i < rectCount; ++i) {
      const pixman_box32_t& box = rects[i];
      // Outward rounding keeps a fractional animation scale from shaving a
      // blurred edge; the node clip is a scissor, so the extra pixel is safe.
      boxes.push_back(
          {static_cast<int>(std::floor(mappedX(box.x1))), static_cast<int>(std::floor(mappedY(box.y1))),
           static_cast<int>(std::ceil(mappedX(box.x2))), static_cast<int>(std::ceil(mappedY(box.y2)))}
      );
    }
    // One validation pass: a union per rectangle is quadratic in the client's rectangle count.
    pixman_region32_t mapped;
    pixman_region32_init_rects(&mapped, boxes.data(), static_cast<int>(boxes.size()));
    pixman_region32_union(out, out, &mapped);
    pixman_region32_fini(&mapped);
  }

  void SurfaceBlur::update(
      wlr_scene_tree* parent, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox,
      fx_corner_radii corners, const wlr_box* clipBox, const SurfaceBlurOptions& options, float surfaceOpacity,
      wlr_scene_buffer* maskSource, const ClientBlurRegion& clientBlur
  ) {
    const Config::Appearance::Blur& cfg = config().appearance.blur;
    const pixman_region32_t* clientRegion = options.honorsClientRequests() ? clientBlur.region : nullptr;
    wlr_box drawBox = nodeBox;
    if (clipBox != nullptr
        && (!wlr_box_intersection(&drawBox, &nodeBox, clipBox) || drawBox.width <= 0 || drawBox.height <= 0)) {
      hide();
      return;
    }
    // A compositor opacity below 1 makes even a client-declared opaque surface
    // reveal the backdrop, so it also requires a blur node. Its opacity does
    // not attenuate the blur itself: client-provided alpha does not either.
    fx_effect_shader* backdrop = options.backdropEffect.empty()
        ? nullptr
        : effectRegistry().preset(options.backdropEffect, EffectKind::Backdrop);
    const int frameTop = std::max(0, options.frameTop);
    drawBox.y -= frameTop;
    drawBox.height += frameTop;
    if (m_backdrop != nullptr && backdrop == nullptr) {
      wlr_scene_node_set_animation(&m_node->node, FX_SLOT_WINDOW, nullptr, nullptr);
      effectRegistry().removeInstance(m_node);
      m_backdrop = nullptr;
    }
    // A client request stands in for the rule: the client knows what its own
    // surface draws, so it does not have to look opaque.
    // An empty request is a client asking for no blur at all, which also overrides the rule; a missing request leaves
    // the rule in charge.
    const bool clientRequested = clientRegion != nullptr;
    const bool clientArea = clientRequested && !pixman_region32_empty(clientRegion);
    const bool ruleEnabled = options.enabled.value_or(false);
    const bool blur = cfg.enabled && (clientArea || (!clientRequested && ruleEnabled));
    const bool want = (backdrop != nullptr || blur)
        && drawBox.width > 0
        && drawBox.height > 0
        && (frameTop > 0 || clientArea || surfaceOpacity < 1.0F || surfaceTransparent(surface, surfaceBox));
    if (!want) {
      hide();
      return;
    }

    // A request already names what to blur, so only a threshold the user set explicitly applies to it.
    const float ignoreAlpha =
        clientArea ? options.requestIgnoreAlpha.value_or(options.ignoreAlpha) : options.ignoreAlpha;
    if (m_node != nullptr && m_masked != (ignoreAlpha > 0.0F)) {
      if (m_backdrop != nullptr) {
        effectRegistry().removeInstance(m_node);
        m_backdrop = nullptr;
      }
      wlr_scene_node_destroy(&m_node->node);
      m_node = nullptr;
    }

    if (m_node == nullptr) {
      m_node = wlr_scene_blur_create(parent, drawBox.width, drawBox.height);
      if (m_node == nullptr) {
        return;
      }
      wlr_scene_node_lower_to_bottom(&m_node->node);
      m_masked = ignoreAlpha > 0.0F;
    }

    wlr_scene_buffer* currentMask = wlr_scene_blur_get_transparency_mask_source(m_node);
    if (maskSource != nullptr) {
      if (currentMask != maskSource) {
        wlr_scene_blur_set_transparency_mask_source(m_node, maskSource);
      }
    } else if (currentMask == nullptr) {
      if (wlr_scene_buffer* mask = findSurfaceBuffer(parent->node, surface)) {
        wlr_scene_blur_set_transparency_mask_source(m_node, mask);
      }
    }

    if (m_node->ignore_alpha != ignoreAlpha) {
      wlr_scene_blur_set_ignore_alpha(m_node, ignoreAlpha);
    }
    const wlr_box titleBand{0, 0, drawBox.width, frameTop};
    wlr_scene_blur_set_unmasked_box(m_node, frameTop > 0 ? &titleBand : nullptr);

    if (backdrop != nullptr && backdrop != m_backdrop) {
      const fx_animation_parameters parameters{};
      wlr_scene_node_set_animation(&m_node->node, FX_SLOT_WINDOW, backdrop, &parameters);
      m_backdrop = backdrop;
    }
    wlr_scene_blur_set_strength(m_node, blur ? 1.0F : 0.0F);
    m_optimized = backdrop == nullptr && options.optimized.value_or(cfg.optimized);
    wlr_scene_blur_set_should_only_blur_bottom_layer(m_node, m_optimized && !m_live);

    wlr_scene_node_set_enabled(&m_node->node, true);
    wlr_scene_node_set_position(&m_node->node, drawBox.x, drawBox.y);
    if (m_node->width != drawBox.width || m_node->height != drawBox.height) {
      wlr_scene_blur_set_size(m_node, drawBox.width, drawBox.height);
    }
    if (m_node->alpha != m_alpha) {
      wlr_scene_blur_set_alpha(m_node, m_alpha);
    }
    wlr_scene_buffer* shapeSource = wlr_scene_blur_get_transparency_mask_source(m_node);
    clipped_region frame{};
    if (frameTop == 0 && shapeSource != nullptr && !wlr_box_empty(&shapeSource->corner_box)) {
      frame = {.area = shapeSource->corner_box, .corners = shapeSource->corners, .inside = true};
      int sourceX = 0;
      int sourceY = 0;
      int blurX = 0;
      int blurY = 0;
      wlr_scene_node_coords(&shapeSource->node, &sourceX, &sourceY);
      wlr_scene_node_coords(&m_node->node, &blurX, &blurY);
      frame.area.x += sourceX - blurX;
      frame.area.y += sourceY - blurY;
      corners = corner_radii_none();
    }
    wlr_scene_blur_set_corner_radii(m_node, corners);
    wlr_scene_blur_set_clipped_region(m_node, frame);
    const pixman_region32_t* shape =
        shapeSource != nullptr ? wlr_scene_node_get_clip_region(&shapeSource->node) : nullptr;
    // A client request is a node clip, never a smaller node: the transparency
    // mask stretches over the whole node, so shrinking it would shift the mask.
    if (shape == nullptr && !clientArea) {
      wlr_scene_node_set_clip_region(&m_node->node, nullptr);
    } else {
      pixman_region32_t clip;
      pixman_region32_init(&clip);
      if (shape != nullptr) {
        pixman_region32_copy(&clip, shape);
        int sourceX = 0;
        int sourceY = 0;
        int blurX = 0;
        int blurY = 0;
        wlr_scene_node_coords(&shapeSource->node, &sourceX, &sourceY);
        wlr_scene_node_coords(&m_node->node, &blurX, &blurY);
        pixman_region32_translate(&clip, sourceX - blurX, sourceY - blurY);
      } else {
        pixman_region32_init_rect(&clip, 0, 0, drawBox.width, drawBox.height);
      }
      if (clientArea) {
        // The request is in surface-local coordinates, which is exactly what surfaceBox measures; only the node
        // ratio (animation scale, resized box) differs.
        pixman_region32_t mapped;
        pixman_region32_init(&mapped);
        mapBlurRegionToNode(*clientRegion, clientBlur.source, drawBox.width, drawBox.height - frameTop, &mapped);
        pixman_region32_translate(&mapped, 0, frameTop);
        pixman_region32_intersect(&clip, &clip, &mapped);
        pixman_region32_fini(&mapped);
      }
      if (frameTop > 0) {
        pixman_region32_union_rect(&clip, &clip, 0, 0, drawBox.width, frameTop);
      }
      wlr_scene_node_set_clip_region(&m_node->node, &clip);
      pixman_region32_fini(&clip);
    }
  }

  void SurfaceBlur::setAlpha(float alpha) {
    m_alpha = alpha;
    if (m_node != nullptr && m_node->alpha != alpha) {
      wlr_scene_blur_set_alpha(m_node, alpha);
    }
  }

  void SurfaceBlur::setLive(bool live) {
    m_live = live;
    if (m_node != nullptr) {
      wlr_scene_blur_set_should_only_blur_bottom_layer(m_node, m_optimized && !m_live);
    }
  }

  void SurfaceBlur::hide() {
    if (m_backdrop != nullptr) {
      wlr_scene_node_set_animation(&m_node->node, FX_SLOT_WINDOW, nullptr, nullptr);
      effectRegistry().removeInstance(m_node);
      m_backdrop = nullptr;
    }
    if (m_node != nullptr) {
      wlr_scene_node_set_enabled(&m_node->node, false);
    }
  }

} // namespace umbriel
