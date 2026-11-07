#pragma once

#include "core/animation.h"

extern "C" {
#include <wlr/util/box.h>
}

#include <cstdint>

struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  // The size a view is currently *drawn* at, which can differ from the committed size: an unacked layout configure, a
  // resize animation, or fullscreen (a mismatched buffer is centered, not scaled). Borders, shadow, blur and output
  // clipping must read this, not the committed geometry. Holds no reference back to its View.
  class ViewPresentation {
  public:
    // Presented size
    int width() const { return m_width; }
    int height() const { return m_height; }
    // Adopt a size outright: map, animation end, or an interactive resize that
    // owns the size itself.
    void setSize(int width, int height);
    // Adopt a size only if it is real and no animation currently owns it.
    void track(int width, int height);

    // Size animation
    bool animating() const { return m_animW.animating() || m_animH.animating(); }
    const AnimatedValue& animation() const { return m_animW.animating() ? m_animW : m_animH; }
    // True when an animation is already heading exactly here, so a repeated
    // layout pass does not restart it from the current interpolated size.
    bool targeting(int width, int height) const;
    // Start from the presented size, not the committed one: mid-animation
    // retargets must continue from what is on screen.
    void animateTo(int width, int height, int durationMs, const AnimationCurve& curve = AnimationCurve{});
    void setRegion(int width, int height);
    // Advance both axes. Returns true when the presented size moved this tick,
    // which is the caller's cue to re-derive everything drawn from it.
    bool tick(double nowMsec);

    // Fullscreen
    void createBackdrop(wlr_scene_tree* parent);
    void setBackdropEnabled(bool enabled);
    // Whether a fullscreen window hides what is behind it. The backdrop shows
    // only for an opaque fullscreen window with a valid tile.
    void setFullscreenOpaque(bool opaque);
    void setBackdropBox(int x, int y, int width, int height);
    // Re-read the backdrop color after a config reload.
    void reloadBackdropColor();
    // Fade the backdrop with its window, so a fading fullscreen window reveals what is behind it.
    void setBackdropAlpha(float alpha);
    // Offsets placing a client buffer that does not match its box: centered in a fullscreen output, negative for an
    // oversized buffer, which crops it equally on both sides; centered in a tile when smaller than it.
    int offsetX() const { return m_offsetX; }
    int offsetY() const { return m_offsetY; }
    // Follows the client's *committed* fullscreen state, never the scheduled intent: a client mid mode-change (wine)
    // would otherwise render as a stale buffer wearing fullscreen chrome. Outside fullscreen, a nonzero `centered`
    // size is drawn content smaller than the tile to center in it.
    void updateFullscreen(
        bool fullscreen, int tileWidth, int tileHeight, wlr_scene_node* surfaceNode, const wlr_box& geometry,
        int centeredWidth = 0, int centeredHeight = 0
    );

    // Present the buffer at the animated size. `content` and `surfaceClip` use surface coordinates. A scene clip
    // alone cannot express this, because it crops 1:1 and caps the destination at the committed surface size.
    void applyCrop(
        wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& geometry, const wlr_box& content,
        const wlr_box& surfaceClip
    ) const;
    // Undo applyCrop: real buffer size, no source box.
    void resetCrop(wlr_scene_tree* tree, wlr_surface* surface) const;

  private:
    int m_width = 0;
    int m_height = 0;
    AnimatedValue m_animW;
    AnimatedValue m_animH;
    wlr_scene_rect* m_backdrop = nullptr;
    float m_backdropAlpha = 1.0F;
    int m_offsetX = 0;
    int m_offsetY = 0;
    bool m_contentCentered = false;
    bool m_fullscreenSized = false;
    bool m_fullscreenOpaque = true;
  };

  // The box a minimizing window collapses to: `resting` scaled about its anchor, with the scaled box's centre on the
  // anchor point (`center` and `bottom_center`) or its top-left corner left where it was (`top_left`).
  // `bottom_center` anchors on the bottom edge of `usable`. Never smaller than one pixel, so the presented box stays
  // valid at every scale.
  wlr_box minimizeCollapseBox(const wlr_box& resting, double scale, const wlr_box& usable, MinimizeAnchor anchor);

} // namespace umbriel
