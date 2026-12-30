#pragma once

#include "view/presentation.h"
#include "view/shell_role.h"

#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class Overview;
  class PointerHold;
  class View;
  struct ViewServices;

  // What a window shows now: the box it is drawn in while its position, size and buffer catch up with the layout, and
  // the crop that fits the buffer to it.
  class WindowPresentation {
  public:
    WindowPresentation(View& view, const ViewServices& services);

    WindowPresentation(const WindowPresentation&) = delete;
    WindowPresentation& operator=(const WindowPresentation&) = delete;

    // Window-geometry box the client has pixels for: its committed geometry, widened towards the size this view was
    // configured to when the surface already holds those pixels. A tiled client that acks a configure and redraws
    // without updating set_window_geometry would otherwise be presented, and cropped, at its old size.
    wlr_box contentBox() const;
    int presentedWidth(const wlr_box& target) const;
    int presentedHeight(const wlr_box& target) const;
    // Canonical box currently presented by this view. The normal scene and overview cards both project this state, so
    // position and size transitions cannot diverge between the two render paths.
    const wlr_box& box() const { return m_box; }
    // Per-frame presentation of a layout-assigned tiled slot. Remembers the unscaled logical box underneath an
    // opening popin or zoom.
    void presentTiledBox(const wlr_box& box);
    void presentTiledBox(
        const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // Present `box` carrying whatever opening inset is running: position the node, adopt the presented size, refresh
    // the derived chrome. Width and height are clamped to at least 1.
    void presentBox(const wlr_box& box);
    void presentBox(
        const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // windows_move owns this established view's box until endLayoutMotion. `direction` feeds its custom shader.
    void beginLayoutMotion(float direction);
    // Finish at the workspace target without falling back to an older committed client buffer. If the configure that
    // supplies the target buffer is still outstanding, compositor presentation remains authoritative until it lands.
    void completeLayoutMotion(const wlr_box& target);
    void endLayoutMotion();
    // Animate the presented size toward a layout-assigned size. Called by Workspace::arrange when it configures the
    // client, so the animation owns the presented size before the clip can report the final size.
    void beginResizeAnimation(int width, int height, bool allowFullscreen = false);
    // Apply the presentation state derived from the view's layout box `target`: fullscreen backdrop, presented size and
    // surface crop, borders, shadow and blur. Containment on the view's own output is the job of the output's clipped
    // scene roots, so nothing here depends on where the output edges are.
    void apply(const wlr_box& target);
    // Re-derive the surface clip from committed state alone (tile geometry when tiled, none otherwise), for the paths
    // that leave presentation-driven cropping behind: map, drag entry, drag drop.
    void resetClip();
    // Keep the isolated toplevel capture scene clipped to the window's committed content bounds.
    void syncCaptureClip();
    // Shows the backdrop only behind a fullscreen window that hides what is under it.
    void syncFullscreenOpaque();
    ViewPresentation& size() { return m_size; }
    const ViewPresentation& size() const { return m_size; }
    // Refresh presentation through whichever owner currently holds the view.
    // Scratchpads are detached from workspaces but still need animated crop
    // and chrome updates.
    void sync();
    // Presentation for a window held by an interactive move: derived from the
    // presented size at the node's current position, so a drag that changes the
    // window's target size keeps its chrome and crop while the layout stays out
    // of it.
    void applyDrag();
    // Undo applyCrop/size-anim buffer state when the animation ends.
    void resetCrop();
    void requestTiledSize(int width, int height);
    // A layout size configure the client has not yet answered with a commit at that size.
    bool tiledSizeRequestPending() const { return m_tiledSizeRequest.has_value(); }
    // Last fractional tiled box before the opening inset. A retarget starts here
    // while windows_in can retain its independent lifecycle effect.
    std::optional<wlr_fbox> tiledMotionBox() const;
    void forgetTiledRequest() { m_tiledSizeRequest.reset(); }
    // The window left the layout: its slot and what was asked for it are gone.
    void leaveTile();
    void windowUnmapped();
    // Advances the position and size animations. True while either runs.
    bool tick(double nowMsec);
    // Overview cards follow the presented box.
    void notifyOverview() const;
    void applySize();
    // Refresh a finished/cancelled resize, retaining layout and pending floating frame ownership.
    void finishSizeAnimation();
    bool sizeAnimating() const;
    bool layoutPresentationOwned() const { return sizeAnimating() || m_layoutHeld; }
    [[nodiscard]] bool settleTiledSizeRequest();
    // Position the node at `box` with any opening inset applied and adopt that presented size, without refreshing the
    // chrome derived from it.
    void placeBox(const wlr_box& box);
    void
    placeBox(const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt);
    // True while an interactive grab owns this view's size, so the layout must
    // not animate it (the drag tracks the pointer 1:1).
    bool sizeGrabActive() const;
    // True while that grab is a resize, which drives the size from the pointer
    // itself. A move grab does not: it may retarget the size once, and the
    // presented size animates there like any other size change.
    bool sizeGrabTracksPointer() const;
    // A pointer resize, and the final request it flushes on release until the client answers, shows the client's frame
    // as drawn: never scaled, cropped 1:1 to a smaller tile, with the opposite edges of a float held in place.
    bool presentsCommittedSize() const;
    void cancelSizeAnimation();
    void updateFullscreen(int width, int height, bool centerDrawn = false, uint32_t endEdges = 0);
    // Apply subsurface clip to the toplevel surface only, not xdg popup children.
    void setClip(const wlr_box* clip);
    bool layoutMotion() const { return m_layoutMotion; }
    float layoutMotionDirection() const { return m_layoutMotionDirection; }

  private:
    struct TiledSizeRequest {
      uint32_t serial = 0;
      int width = 0;
      int height = 0;
      // The committed content and buffer size when the request went out.
      SurfaceSize base;
      SurfaceSize baseBuffer;
    };

    // Record the dimensions currently rendered by the scene. Client geometry can lag a layout configure, so
    // presentation consumers must not infer their size independently from the committed geometry.
    void track(int width, int height);
    // Scale-then-crop presentation of the primary buffer during a size
    // animation; surfaceClip is the visible presented region in surface coords.
    void applyCrop(const wlr_box& content, const wlr_box& surfaceClip);
    // The tile edges an edge drag keeps the client's last frame against: those opposite a start edge that moved.
    uint32_t edgeDragEndEdges(const wlr_box& target);

    View& m_view;
    Overview& m_overview;
    const PointerHold& m_hold;

    // The tile box when the current edge drag first presented it.
    std::optional<wlr_box> m_edgeDragStart;
    // applyCrop programmed the buffer; the surface clip alone no longer describes it.
    bool m_cropActive = false;
    ViewPresentation m_size;
    wlr_box m_box{};
    // Last fractional slot supplied by the workspace, before a tiled popin or zoom
    // applies its inset. Retargeting must not scale that inset a second time.
    wlr_fbox m_tiledBox{};
    // The workspace's layout motion currently drives the presented box.
    bool m_layoutMotion = false;
    // A completed layout motion keeps its final logical size until the client commit for that configure arrives.
    bool m_layoutHeld = false;
    std::optional<TiledSizeRequest> m_tiledSizeRequest;
    float m_layoutMotionDirection = 1.0F;
  };

} // namespace umbriel
