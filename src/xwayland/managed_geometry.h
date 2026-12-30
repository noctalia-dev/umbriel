#pragma once

#include "xwayland/outputs.h"
#include "xwayland/xwayland_extents.h"

#include <climits>
#include <optional>

struct wlr_xwayland_surface_configure_event;

namespace umbriel {

  // The geometry of a managed X11 window: what its client asked for, what the compositor wants, and what the X server
  // was last told. The three differ, because X11 has no acknowledgement and a scale does not always convert back.
  class ManagedXwaylandGeometry {
  public:
    struct Size {
      int width = 0;
      int height = 0;
    };
    // In X coordinates.
    struct Configured {
      int x = INT_MIN;
      int y = INT_MIN;
      int width = 0;
      int height = 0;

      bool operator==(const Configured&) const = default;
    };
    // Where the window rests, for the next configure.
    struct Placement {
      XwaylandRegion region;
      XwaylandFrameExtents extents;
      // The content's position in X coordinates.
      int x = 0;
      int y = 0;
      // Covers its output, so its margins do not apply.
      bool fullscreen = false;
      // Mid-animation: the last position stands until the motion comes to rest.
      bool moving = false;
      // The size of a window that keeps its own.
      std::optional<Size> fixed;
      // The size the X window has.
      Size actual;
    };

    // A new managed window, at the size it was created with.
    void reset(int width, int height);

    // X pixels per layout unit: the scale of the window's output when X11 clients see outputs at their physical
    // resolution, else 1.
    double scale() const { return m_scale; }
    void setScale(double scale) { m_scale = scale; }
    // An X11 length in layout units, rounded as the scene rounds the drawn surface.
    int toLayout(int length) const;

    // Records the size the client asks for.
    void noteRequest(const wlr_xwayland_surface_configure_event& event);
    // A game that switches to an emulated RandR mode resizes its fullscreen window to that mode at the output origin.
    // Xwayland scales such a window up to the output through a viewport, but only while it is exactly that size.
    void noteFullscreenRequest(const wlr_xwayland_surface_configure_event& event, const XwaylandRegion& region);
    void clearEmulatedMode() { m_emulated.reset(); }

    // The size the compositor wants, in layout units (0 = the client's own).
    Size scheduled() const { return m_scheduled; }
    void schedule(Size size) { m_scheduled = size; }
    // The window already has this size, so there is nothing to send.
    void adopt(Size size, Size actual);

    const Configured& configured() const { return m_configured; }
    bool placed() const { return m_configured.x != INT_MIN; }
    // The next configure is sent even when it repeats the last one.
    void invalidate() { m_configured.x = INT_MIN; }
    // The configure that puts the window at `placement`, or empty when the X server already has it.
    [[nodiscard]] std::optional<Configured> next(const Placement& placement);

  private:
    Size sizeFor(const Placement& placement, const XwaylandBox& inflated) const;

    double m_scale = 1.0;
    // In X pixels; the size it was created with until it asks.
    Size m_requested;
    Size m_scheduled;
    // The size of the emulated RandR mode a fullscreen window switched to, in X pixels, while it fills the output that
    // way.
    std::optional<Size> m_emulated;
    Configured m_configured;
  };

} // namespace umbriel
