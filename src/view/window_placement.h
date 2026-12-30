#pragma once

#include <cstdint>
#include <optional>

struct wlr_box;
struct wlr_xdg_popup;

namespace umbriel {

  class DesktopOutputs;
  class FocusManager;
  class Overview;
  class PointerHold;
  class SceneRoots;
  class StateEvents;
  class View;
  struct SceneContext;

  // `Detached` re-tiles without inserting into the layout, for a caller that places the window itself (an interactive
  // drag drops it at its own target).
  enum class TilePlacement : std::uint8_t { Layout, Detached };

  // The scrolling extent to restore when returned to tiled. A pixel rule stays pixel-based until first use.
  struct SavedScrollingExtent {
    std::optional<int> px;
    std::optional<double> fraction;
    explicit operator bool() const { return px || fraction; }
  };

  // Whether a window is a tile, a float, or pinned, and how it goes from one to another.
  class WindowPlacement {
  public:
    WindowPlacement(
        View& view, const SceneContext& scene, StateEvents& events, Overview& overview, FocusManager& focus,
        const PointerHold& hold
    );

    WindowPlacement(const WindowPlacement&) = delete;
    WindowPlacement& operator=(const WindowPlacement&) = delete;

    bool tiled() const { return m_tiled; }
    bool floating() const { return !m_tiled; }
    bool floatedByStacking() const { return m_floatedByStacking; }
    // Attachments share the pinned state of their placement root.
    bool pinned() const;
    // This window's own state, whatever it is attached to.
    bool ownPinned() const { return m_pinned; }
    // True when unpinning puts the window back in the tiled layout, because
    // that is where it was pinned from.
    bool restoresTiledOnUnpin() const { return m_restoreTiledAfterUnpin; }
    // What the window opens as, before the layout knows it.
    void setOpening(bool tiled) { m_tiled = tiled; }
    // Detach from the scrolling layout (float) or re-insert as a tiled column.
    void setFloating(bool floating, bool focus = true, TilePlacement placement = TilePlacement::Layout);
    void toggleFloating(bool focus = true);
    void floatForStacking();
    void adoptStackingFloat();
    // The window stays a float when its workspace leaves stacking.
    void keepFloating() { m_floatedByStacking = false; }
    void togglePinned();
    // Forget a pin whose scene state the caller takes over.
    void dropPinned();
    // The same for fullscreen, which returns to the pin afterwards.
    void suspendPinned() { m_pinned = false; }
    // The box this window is headed for: the output when fullscreen, its presented slot when tiled, which is the usable
    // area when maximized to edges, else its own position at the size it is resizing to. Valid ahead of the animation
    // that carries the node there and of the client's resize, and settles a pending arrange to get there.
    wlr_box targetBox() const;
    // Keeps a popup of this window on the output, or inside its usable area.
    void unconstrainPopup(wlr_xdg_popup* popup) const;
    // Restore the global pinned scene layer after temporary drag reparenting.
    void restorePinnedSceneParent();
    // Apply the pinned state: reparent to the global pinned layer, resync presentation, and notify the overview.
    void applyPinnedState();
    void setPinned(bool pinned, bool focus);
    const SavedScrollingExtent& savedScrollingExtent() const { return m_savedScrollingExtent; }
    void setSavedScrollingExtent(const SavedScrollingExtent& extent) { m_savedScrollingExtent = extent; }

  private:
    View& m_view;
    const DesktopOutputs& m_outputs;
    SceneRoots& m_roots;
    StateEvents& m_events;
    Overview& m_overview;
    FocusManager& m_focus;
    const PointerHold& m_hold;

    bool m_tiled = false;
    // Floating because its workspace uses stacking; tiles again when moved to a tiling layout.
    bool m_floatedByStacking = false;
    bool m_pinned = false;
    bool m_restoreTiledAfterUnpin = false;
    SavedScrollingExtent m_savedScrollingExtent;
  };

} // namespace umbriel
