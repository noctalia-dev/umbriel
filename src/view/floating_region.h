#pragma once

#include "config/window_region.h"
#include "view/floating.h"

#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class PointerHold;
  class StateEvents;
  class View;
  class Workspace;
  struct ResolvedLayoutConfig;
  struct ViewServices;

  // A float placed in a half or quarter of its output, and the normal box it goes back to.
  class FloatingRegion {
  public:
    FloatingRegion(View& view, const ViewServices& services);

    FloatingRegion(const FloatingRegion&) = delete;
    FloatingRegion& operator=(const FloatingRegion&) = delete;

    std::optional<WindowRegion> current() const { return m_region; }
    // The content box of `region`, or null when it cannot hold the window.
    std::optional<wlr_box>
    boxFor(WindowRegion region, const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // True for a float that is free to be sized: not attached, pinned or fullscreen.
    bool available() const;
    // Only creating a placement requires stacking. Restore and cleanup check available() instead, so a layout change
    // cannot strand region state.
    bool canSet(const Workspace* destination = nullptr) const;
    // A pointer drop can preserve its normal restore origin without moving the frame away from the release point.
    bool set(WindowRegion region, std::optional<FloatingPoint> restoreOrigin = std::nullopt);
    void clear(bool animate = true);
    // Drops the region without restoring the normal box.
    void forget(bool keepResizePhysics = false);
    void refit();

  private:
    View& m_view;
    StateEvents& m_events;
    const PointerHold& m_hold;

    std::optional<WindowRegion> m_region;
    std::optional<wlr_box> m_restoreBox;
    wlr_box m_box{};
  };

} // namespace umbriel
