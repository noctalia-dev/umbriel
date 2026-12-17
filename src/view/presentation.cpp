#include "view/presentation.h"

#include "config/config.h"
#include "scene/color.h"
#include "view/presented_crop.h"

// clang-format off
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on

namespace umbriel {

  void PositionPixelAlignment::update(
      const AnimatedValue& position, double extent, double scale, double origin, bool resizing
  ) {
    if (position.animating() && m_transitionId == position.transitionId() && m_scale == scale && m_origin == origin) {
      return;
    }

    from.reset();
    target.reset();
    roundingMargin = 0.25;
    m_transitionId = position.animating() ? position.transitionId() : 0;
    m_scale = scale;
    m_origin = origin;
    if (!position.animating() || resizing || extent <= 0.0 || !std::isfinite(scale) || scale <= 0.0) {
      return;
    }

    // Center the origin in the near and far edges' resting rounding cells.
    const double pixels = extent * scale;
    const auto cell = [extent, pixels, scale, origin](double value) {
      const double near = std::round((value - origin) * scale);
      const double far = std::round((value + extent - origin) * scale);
      const double lower = std::max(near - 0.5, far - 0.5 - pixels);
      const double upper = std::min(near + 0.5, far + 0.5 - pixels);
      return std::pair{(lower + upper) / 2.0, (upper - lower) / 2.0};
    };

    const auto [targetPixels, margin] = cell(position.target());
    from = cell(position.from()).first;
    target = targetPixels;
    roundingMargin = std::min(0.25, margin);
  }

  // Presented size
  void ViewPresentation::setSize(double width, double height) {
    m_width = width;
    m_height = height;
  }

  void ViewPresentation::track(int width, int height) {
    if (animating() || width <= 0 || height <= 0) {
      return;
    }
    // Reapplying derived integer geometry must not discard an animated fraction.
    if (width != this->width() || height != this->height()) {
      setSize(width, height);
    }
  }

  // Size animation
  bool ViewPresentation::targeting(int width, int height) const {
    return animating() && width == static_cast<int>(m_animW.target()) && height == static_cast<int>(m_animH.target());
  }

  void ViewPresentation::animateTo(int width, int height, int durationMs, const AnimationCurve& curve) {
    // A tween still presenting this size keeps its speed through the retarget; anything else starts from the size
    // shown.
    const auto restart = [](AnimatedValue& anim, double shown) {
      if (!anim.animating() || std::lround(anim.presentedCurrent()) != std::lround(shown)) {
        anim.snap(shown);
      }
    };
    restart(m_animW, m_width);
    m_animW.retarget(width, durationMs, curve);
    restart(m_animH, m_height);
    m_animH.retarget(height, durationMs, curve);
    m_alignmentW.reset();
    m_alignmentH.reset();
    m_alignmentHeld = false;
  }

  void ViewPresentation::setRegion(int width, int height) {
    m_animW.snap(width);
    m_animH.snap(height);
    m_alignmentW.reset();
    m_alignmentH.reset();
    m_alignmentHeld = false;
  }

  bool ViewPresentation::tick(
      double nowMsec, double pixelsPerUnit, double originX, double originY, std::optional<double> targetWidthPixels,
      std::optional<double> targetHeightPixels, std::optional<PositionOrigins> positionX,
      std::optional<PositionOrigins> positionY
  ) {
    const bool wasAlignmentHeld = m_alignmentHeld;
    const PositionOrigins originsX = positionX.value_or(PositionOrigins{originX, originX, originX, originX});
    const PositionOrigins originsY = positionY.value_or(PositionOrigins{originY, originY, originY, originY});
    const auto align = [pixelsPerUnit](
                           const AnimatedValue& animation, std::optional<PixelAlignment>& alignment,
                           const PositionOrigins& position, std::optional<double> targetPixels
                       ) {
      if ((!animation.animating() && (!alignment || !position.animating))
          || !std::isfinite(pixelsPerUnit)
          || pixelsPerUnit <= 0.0) {
        alignment.reset();
        return;
      }

      if (!alignment || alignment->scale != pixelsPerUnit) {
        // Retain the starting grid until retargeting. Following this frame's position
        // would move the far edge backward when the near edge crosses a rounding boundary.
        alignment = PixelAlignment{
            pixelsPerUnit,
            position.presentedFrom,
            std::round((animation.from() - position.from) * pixelsPerUnit),
            0.0,
        };
      }

      // Follow the position endpoint, not its per-frame origin. When a move
      // settles before the resize, its logical origin replaces the aligned one.
      alignment->targetPixels = (position.presentedTo - alignment->origin) * pixelsPerUnit
          + targetPixels.value_or(std::round((animation.target() - position.to) * pixelsPerUnit));
    };

    align(m_animW, m_alignmentW, originsX, targetWidthPixels);
    align(m_animH, m_alignmentH, originsY, targetHeightPixels);
    std::optional<double> fromWidthPixels;
    std::optional<double> fromHeightPixels;
    if (m_alignmentW) {
      originX = m_alignmentW->origin;
      fromWidthPixels = m_alignmentW->fromPixels;
      targetWidthPixels = m_alignmentW->targetPixels;
    }
    if (m_alignmentH) {
      originY = m_alignmentH->origin;
      fromHeightPixels = m_alignmentH->fromPixels;
      targetHeightPixels = m_alignmentH->targetPixels;
    }

    const bool movedW = m_animW.tick(nowMsec);
    const bool movedH = m_animH.tick(nowMsec);
    // Far edges combine position and size motion, so reserve half of their rounding margin for each timeline.
    static_cast<void>(
        m_animW.finishPixelAlignedSpringTail(pixelsPerUnit, originX, targetWidthPixels, fromWidthPixels, 0.25)
    );
    static_cast<void>(
        m_animH.finishPixelAlignedSpringTail(pixelsPerUnit, originY, targetHeightPixels, fromHeightPixels, 0.25)
    );
    m_alignmentHeld = (!m_animW.animating() && m_alignmentW && originsX.animating)
        || (!m_animH.animating() && m_alignmentH && originsY.animating);
    if (!movedW && !movedH && !wasAlignmentHeld && !m_alignmentHeld) {
      return false;
    }
    const auto presented = [pixelsPerUnit](
                               const AnimatedValue& animation, std::optional<PixelAlignment>& alignment,
                               const PositionOrigins& position, double origin, std::optional<double> targetPixels,
                               std::optional<double> fromPixels
                           ) {
      if (animation.animating()) {
        return animation.pixelAlignedCurrent(pixelsPerUnit, origin, targetPixels, fromPixels);
      }
      if (alignment && position.animating) {
        // Releasing the aligned size while the near edge still moves can cross
        // the far edge's rounding boundary on the resize's completion frame.
        return alignment->origin + alignment->targetPixels / alignment->scale;
      }
      alignment.reset();
      return animation.current();
    };
    setSize(
        presented(m_animW, m_alignmentW, originsX, originX, targetWidthPixels, fromWidthPixels),
        presented(m_animH, m_alignmentH, originsY, originY, targetHeightPixels, fromHeightPixels)
    );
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
      int drawnWidth, int drawnHeight, uint32_t endEdges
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
    const auto drawnOffset = [validSize](int tile, int drawn, bool atEnd) {
      if (drawn <= 0 || !validSize) {
        return 0;
      }
      return atEnd ? tile - drawn : std::max(0, (tile - drawn) / 2);
    };
    m_offsetX = drawnOffset(tileWidth, drawnWidth, (endEdges & WLR_EDGE_RIGHT) != 0);
    m_offsetY = drawnOffset(tileHeight, drawnHeight, (endEdges & WLR_EDGE_BOTTOM) != 0);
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
            // A subsurface can supply part of the window, such as a title bar above the main surface. Scale both
            // edges of the main surface about the window origin and draw only its share of the presented clip.
            const auto project = [](int edge, int origin, double scale) {
              return origin + static_cast<int>(std::lround((edge - origin) * scale));
            };
            const int x = project(0, ctx.geometry->x, ctx.scaleX);
            const int y = project(0, ctx.geometry->y, ctx.scaleY);
            const wlr_box projected{
                x,
                y,
                project(width, ctx.geometry->x, ctx.scaleX) - x,
                project(height, ctx.geometry->y, ctx.scaleY) - y,
            };
            wlr_box dst{};
            if (!wlr_box_intersection(&dst, &projected, ctx.clip)) {
              return;
            }
            wlr_scene_node_set_position(&buffer->node, dst.x, dst.y);
            wlr_scene_buffer_set_source_box(buffer, &src);
            wlr_scene_buffer_set_dest_size(buffer, dst.width, dst.height);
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

} // namespace umbriel
