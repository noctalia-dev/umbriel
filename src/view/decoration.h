#pragma once

#include "config/config.h"
#include "scene/border_rect.h"
#include "scene/chrome_frame.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

struct wlr_scene_border;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  // Everything drawn around a view's surface: inner and outer border rings, blur behind the surface, and drop shadow.
  // The shadow container is a child of the view's frame, below its content; a tile's container is instead lent to the
  // workspace's tile shadow layer, so tiles never shadow each other. Holds no reference back to its View: per-view
  // state (content size, corner radius, fade alpha, focus) arrives as arguments.
  class ViewDecoration {
  public:
    // The single node resolves inner and outer colors from one shared curve.
    void ensureBorders(wlr_scene_tree* parent);
    // True while the ring exists and is showing. Fullscreen disables the tree
    // rather than destroying it, so existence alone does not answer this.
    bool bordersVisible() const;
    wlr_scene_tree* borderTree() const { return m_borderTree; }
    void setBordersEnabled(bool enabled);
    void updateBorderGeometry(int contentWidth, int contentHeight, const ChromeFrame& frame);
    // `alpha` premultiplies the border color (and the attached-corner mask from `m_borderColors.unfocused`) so a
    // fading view's ring and corner mask fade with it.
    void setBorderRawColors(const std::array<float, 4>& inner, const std::array<float, 4>& outer, float alpha);
    // [colors.border] with the last applied rule's overrides.
    const Config::Colors::Border& borderColors() const { return m_borderColors; }
    // [appearance] border widths and corner_radius with the last applied rule's overrides.
    int borderWidth() const { return m_borderWidth; }
    int outerBorderWidth() const { return m_outerBorderWidth; }
    int cornerRadius() const { return m_cornerRadius; }
    int totalBorderWidth() const { return m_borderWidth + m_outerBorderWidth; }
    // Transparent margin a border effect paints into. True when it changed.
    bool setBorderPadding(int padding);
    int borderPadding() const { return m_borderPadding; }
    // `WLR_EDGE_*` bitmask of tiled edges touching an adjacent tiled window. True when changed.
    bool setAttachedEdges(std::uint32_t edges);
    std::uint32_t attachedEdges() const { return m_attachedEdges; }
    // Copy the border into a close-animation snapshot tree, using its currently drawn straight colors and opacity.
    void snapshotBorders(
        wlr_scene_tree* snapshot, const std::array<float, 4>& innerColor, const std::array<float, 4>& outerColor,
        float opacity, std::vector<BorderSnapshot>& out
    ) const;
    // Take the rule's blur options, border colors, and decoration overrides. True when the ring geometry, corner
    // radius, or shadow switch changed, so the caller redraws them.
    bool applyRule(const ResolvedWindowRule& rule);

    // Blur
    SurfaceBlurOptions blurOptions() const { return m_blurOptions; }
    wlr_scene_blur* blurNode() const { return m_blur.node(); }
    SurfaceBlurOptions popupBlurOptions() const { return m_popupBlurOptions; }
    void updateBlur(
        wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& geometry,
        fx_corner_radii corners, const wlr_box* clip, float surfaceOpacity, float blurAlpha,
        const SurfaceBlurOptions& options, const ClientBlurRegion& clientBlur = {}
    );
    void hideBlur();
    void setBlurLive(bool live) { m_blur.setLive(live); }

    // Shadow
    void createShadow(wlr_scene_tree* frame);
    // Lend the container to `pool` at the frame's position and visibility, or return it below the frame's content when
    // `pool` is null.
    void poolShadow(wlr_scene_tree* frame, wlr_scene_tree* pool, int x, int y, bool enabled);
    bool shadowPooled() const { return m_shadowPooled; }
    // Only a pooled container needs these; under the frame it inherits both.
    void setShadowPosition(int x, int y);
    bool setShadowFractionalTransform(double x, double y, double scaleX, double scaleY);
    void setShadowEnabled(bool enabled);
    void updateShadow(
        int contentWidth, int contentHeight, int borderInset, int cornerRadius, const FrameExtension& extension
    );
    void hideShadow();
    void setShadowAnimationSource(wlr_scene_node* source) { m_shadow.setAnimationSource(source); }
    // `inPool` places the copy under every window of `parent`, otherwise directly below `source`.
    ShadowSnapshot snapshotShadow(wlr_scene_tree* parent, wlr_scene_node* source, bool inPool) const {
      return m_shadow.snapshot(parent, source, inPool);
    }
    const wlr_scene_shadow* shadowNode() const { return m_shadow.node(); }

    // Shadows follow the full view opacity. Blur follows only transition
    // opacity, otherwise a window rule attenuates the backdrop twice.
    void setAlpha(float decorationAlpha, float blurAlpha);
    // Both effects off, without touching the border ring (unmap path).
    void hideEffects();

  private:
    wlr_scene_tree* m_borderTree = nullptr;
    wlr_scene_border* m_border = nullptr;
    wlr_scene_rect* m_cornerMask = nullptr;
    Config::Colors::Border m_borderColors = config().colors.border;
    int m_borderWidth = config().appearance.borderWidth;
    int m_outerBorderWidth = config().appearance.outerBorderWidth;
    int m_cornerRadius = config().appearance.cornerRadius;
    int m_borderPadding = 0;
    std::uint32_t m_attachedEdges = 0;
    std::optional<bool> m_ruleShadow;
    SurfaceBlur m_blur;
    SurfaceBlurOptions m_blurOptions;
    SurfaceBlurOptions m_popupBlurOptions;
    SurfaceShadow m_shadow;
    wlr_scene_tree* m_shadowContainer = nullptr;
    bool m_shadowPooled = false;
  };

} // namespace umbriel
