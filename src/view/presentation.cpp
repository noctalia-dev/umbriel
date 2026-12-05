#include "view/presentation.h"

#include "config/config.h"
#include "scene/color.h"
#include "view/presented_crop.h"

// clang-format off
#include <algorithm>
#include <array>
#include <cmath>
#include "wlr.h"
// clang-format on

namespace umbriel {

  // Presented size
  void ViewPresentation::setSize(int width, int height) {
    m_width = width;
    m_height = height;
  }

  void ViewPresentation::track(int width, int height) {
    if (animating() || width <= 0 || height <= 0) {
      return;
    }
    m_width = width;
    m_height = height;
  }

  // Size animation
  bool ViewPresentation::targeting(int width, int height) const {
    return animating() && width == static_cast<int>(m_animW.target()) && height == static_cast<int>(m_animH.target());
  }

  void ViewPresentation::animateTo(int width, int height, int durationMs, const AnimationCurve& curve) {
    // A tween still presenting this size keeps its speed through the retarget; anything else starts from the size
    // shown.
    const auto restart = [](AnimatedValue& anim, int shown) {
      if (!anim.animating() || std::lround(anim.current()) != shown) {
        anim.snap(shown);
      }
    };
    restart(m_animW, m_width);
    m_animW.retarget(width, durationMs, curve);
    restart(m_animH, m_height);
    m_animH.retarget(height, durationMs, curve);
  }

  void ViewPresentation::setRegion(int width, int height) {
    m_animW.snap(width);
    m_animH.snap(height);
  }

  bool ViewPresentation::tick(double nowMsec) {
    const bool movedW = m_animW.tick(nowMsec);
    const bool movedH = m_animH.tick(nowMsec);
    // A carried-speed spring settles on its own solver; stop it once no pixel can change.
    static_cast<void>(m_animW.finishSpringTail(1.0));
    static_cast<void>(m_animH.finishSpringTail(1.0));
    if (!movedW && !movedH) {
      return false;
    }
    m_width = static_cast<int>(std::lround(m_animW.current()));
    m_height = static_cast<int>(std::lround(m_animH.current()));
    return true;
  }

  // Fullscreen
  void ViewPresentation::createBackdrop(wlr_scene_tree* parent) {
    static constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
    m_backdrop = wlr_scene_rect_create(parent, 0, 0, kClear.data());
    reloadBackdropColor();
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
    wlr_scene_node_set_enabled(&m_backdrop->node, false);
  }

  void ViewPresentation::setBackdropEnabled(bool enabled) {
    if (m_backdrop != nullptr) {
      wlr_scene_node_set_enabled(&m_backdrop->node, enabled);
    }
  }

  void ViewPresentation::setFullscreenOpaque(bool opaque) {
    m_fullscreenOpaque = opaque;
    setBackdropEnabled(m_fullscreenSized && m_fullscreenOpaque);
  }

  void ViewPresentation::setBackdropBox(int x, int y, int width, int height) {
    if (m_backdrop != nullptr) {
      wlr_scene_node_set_position(&m_backdrop->node, x, y);
      wlr_scene_rect_set_size(m_backdrop, width, height);
    }
  }

  void ViewPresentation::reloadBackdropColor() {
    if (m_backdrop != nullptr) {
      float color[4]{};
      premultiplied(color, config().colors.backdrop, m_backdropAlpha);
      wlr_scene_rect_set_color(m_backdrop, color);
    }
  }

  void ViewPresentation::setBackdropAlpha(float alpha) {
    m_backdropAlpha = alpha;
    reloadBackdropColor();
  }

  void ViewPresentation::updateFullscreen(
      bool fullscreen, int tileWidth, int tileHeight, wlr_scene_node* surfaceNode, const wlr_box& geometry,
      int centeredWidth, int centeredHeight
  ) {
    const bool validSize = tileWidth > 0 && tileHeight > 0;
    m_fullscreenSized = fullscreen && validSize;
    setBackdropEnabled(m_fullscreenSized && m_fullscreenOpaque);
    if (m_fullscreenSized) {
      setBackdropBox(0, 0, tileWidth, tileHeight);
      m_offsetX = fullscreenCenterOffset(tileWidth, geometry.width);
      m_offsetY = fullscreenCenterOffset(tileHeight, geometry.height);
      if (surfaceNode != nullptr) {
        // The wlroots xdg scene helper resets this to (-geo.x, -geo.y) on every
        // commit; our commit handler re-applies the centering offset afterwards.
        wlr_scene_node_set_position(surfaceNode, m_offsetX - geometry.x, m_offsetY - geometry.y);
      }
      m_contentCentered = m_offsetX != 0 || m_offsetY != 0;
      return;
    }
    m_offsetX = centeredWidth > 0 && validSize ? std::max(0, (tileWidth - centeredWidth) / 2) : 0;
    m_offsetY = centeredHeight > 0 && validSize ? std::max(0, (tileHeight - centeredHeight) / 2) : 0;
    const bool centered = m_offsetX != 0 || m_offsetY != 0;
    if (!fullscreen && (centered || m_contentCentered)) {
      if (surfaceNode != nullptr) {
        wlr_scene_node_set_position(surfaceNode, m_offsetX - geometry.x, m_offsetY - geometry.y);
      }
      m_contentCentered = centered;
    }
  }

  // Buffer crop
  void ViewPresentation::applyCrop(
      wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& geometry, const wlr_box& content,
      const wlr_box& surfaceClip
  ) const {
    if (geometry.width <= 0 || geometry.height <= 0 || content.width <= 0 || content.height <= 0) {
      return;
    }
    struct Ctx {
      wlr_scene_tree* tree;
      wlr_surface* rootSurface;
      const wlr_box* geometry;
      const wlr_box* content;
      const wlr_box* clip;
      double scaleX;
      double scaleY;
    } ctx{
        tree,
        surface,
        &geometry,
        &content,
        &surfaceClip,
        static_cast<double>(content.width) / geometry.width,
        static_cast<double>(content.height) / geometry.height,
    };

    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          auto& ctx = *static_cast<Ctx*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr || wlr_surface_get_root_surface(sceneSurface->surface) != ctx.rootSurface) {
            return;
          }
          wlr_surface* surf = sceneSurface->surface;
          wlr_fbox base{};
          wlr_surface_get_buffer_source_box(surf, &base);
          // Geometry, content, and clip are in scene units, which differ from surface units when it is drawn scaled.
          int width = 0;
          int height = 0;
          wlr_scene_surface_get_size(sceneSurface, &width, &height);
          if (surf == ctx.rootSurface) {
            const wlr_fbox src = croppedSourceBox(base, *ctx.geometry, *ctx.content, *ctx.clip, width, height);
            if (src.width <= 0 || src.height <= 0) {
              return;
            }
            wlr_scene_buffer_set_source_box(buffer, &src);
            wlr_scene_buffer_set_dest_size(buffer, ctx.clip->width, ctx.clip->height);
            return;
          }
          // Subsurfaces (e.g. browser compositor quads/overlays) must scale and reposition proportionally with the
          // root surface during a resize animation, otherwise they remain 1:1 and jump out of alignment.
          if (width <= 0 || height <= 0) {
            return;
          }
          // Compute the subsurface's unscaled origin relative to the content box from its parent tree chain
          // (excluding buffer->node's own offset, which we may have modified on a previous animation tick).
          int parentX = 0;
          int parentY = 0;
          for (wlr_scene_tree* ancestor = buffer->node.parent; ancestor != nullptr && ancestor != ctx.tree;
               ancestor = ancestor->node.parent) {
            parentX += ancestor->node.x;
            parentY += ancestor->node.y;
          }
          const int targetX = static_cast<int>(std::lround(parentX * ctx.scaleX));
          const int targetY = static_cast<int>(std::lround(parentY * ctx.scaleY));
          const int targetW = std::max(1, static_cast<int>(std::lround(width * ctx.scaleX)));
          const int targetH = std::max(1, static_cast<int>(std::lround(height * ctx.scaleY)));
          wlr_scene_node_set_position(&buffer->node, targetX - parentX, targetY - parentY);
          wlr_scene_buffer_set_source_box(buffer, &base);
          wlr_scene_buffer_set_dest_size(buffer, targetW, targetH);
        },
        &ctx
    );
  }

  void ViewPresentation::resetCrop(wlr_scene_tree* tree, wlr_surface* surface) const {
    wlr_scene_node_for_each_buffer(
        &tree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          auto* target = static_cast<wlr_surface*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr || wlr_surface_get_root_surface(sceneSurface->surface) != target) {
            return;
          }
          wlr_scene_buffer_set_source_box(buffer, nullptr);
          if (sceneSurface->surface != target) {
            wlr_scene_node_set_position(&buffer->node, 0, 0);
          }
          int width = 0;
          int height = 0;
          wlr_scene_surface_get_size(sceneSurface, &width, &height);
          wlr_scene_buffer_set_dest_size(buffer, width, height);
        },
        surface
    );
  }

  wlr_box minimizeCollapseBox(const wlr_box& resting, double scale, const wlr_box& usable, MinimizeAnchor anchor) {
    const double factor = std::clamp(scale, 0.0, 1.0);
    wlr_box collapsed = resting;
    collapsed.width = std::max(1, static_cast<int>(std::lround(resting.width * factor)));
    collapsed.height = std::max(1, static_cast<int>(std::lround(resting.height * factor)));
    switch (anchor) {
    case MinimizeAnchor::Center:
      // The scaled box keeps the resting centre.
      collapsed.x = resting.x + (resting.width - collapsed.width) / 2;
      collapsed.y = resting.y + (resting.height - collapsed.height) / 2;
      break;
    case MinimizeAnchor::Left:
      collapsed.x = usable.x;
      collapsed.y = usable.y + (usable.height - collapsed.height) / 2;
      break;
    case MinimizeAnchor::Right:
      collapsed.x = usable.x + usable.width - collapsed.width;
      collapsed.y = usable.y + (usable.height - collapsed.height) / 2;
      break;
    case MinimizeAnchor::TopCenter:
      collapsed.x = usable.x + (usable.width - collapsed.width) / 2;
      collapsed.y = usable.y;
      break;
    case MinimizeAnchor::BottomCenter:
      collapsed.x = usable.x + (usable.width - collapsed.width) / 2;
      collapsed.y = usable.y + usable.height - collapsed.height;
      break;
    }
    return collapsed;
  }

} // namespace umbriel
