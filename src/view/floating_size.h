#pragma once

#include "view/floating.h"

#include <array>
#include <cstdint>
#include <optional>

struct wlr_box;

namespace umbriel {

  class PointerHold;
  class View;
  struct ResolvedWindowRule;
  struct ViewServices;

  // The size a float asks its client for: one configure in flight, the latest request behind it, and the edges a
  // pointer resize holds still.
  class FloatingSize {
  public:
    FloatingSize(View& view, const ViewServices& services);

    FloatingSize(const FloatingSize&) = delete;
    FloatingSize& operator=(const FloatingSize&) = delete;

    // Send a floating size configure; the pending request is the resize-action basis until committed.
    void request(int width, int height);
    // The pending compositor request, else the committed geometry.
    std::array<int, 2> current() const;
    // The size a float episode lands on: the remembered floating size, else the
    // last size the client acked, was configured with, or was assigned.
    std::array<int, 2> restoreSize() const;
    void beginResize(uint32_t edges);
    void resize(int width, int height);
    void finishResize();
    // Take the size the client chose once it has answered the last request.
    void adoptClientSize();
    // Keep the edges of `anchor` opposite `edges` still until the next request settles.
    void anchorResize(const wlr_box& anchor, uint32_t edges);
    // Present the next answer the way a pointer resize does.
    void settleAsPointer() { m_pointerSettling = m_configure.has_value(); }
    const FloatingSizeRequest& sizeRequest() const { return m_request; }
    // Whether an X11 configure may go out now. Pointer motion requests sizes faster than X clients redraw.
    bool takeConfigureDue();
    bool throttled() const { return m_configure && m_configure->throttled; }
    // Keep floats visually at the last requested size while client geometry lags.
    void syncSurfaceClip();
    // Sends the queued request once the client has drawn for the last one.
    void commit();
    void clearRequest();
    void syncResizePosition();
    // The size the floating rules ask for, zero on an axis they leave alone.
    std::array<int, 2> ruleSize(const ResolvedWindowRule& rule, const wlr_box& usable) const;
    bool pointerSettling() const { return m_pointerSettling; }

  private:
    // Retire the floating size request once the client has answered it.
    [[nodiscard]] bool retireRequest();
    void clearPointerSettling();
    void send(int width, int height);

    View& m_view;
    const PointerHold& m_hold;

    // The latest desired size.
    FloatingSizeRequest m_request;
    // One delivered configure.
    std::optional<FloatingSizeConfigure> m_configure;
    bool m_deferXwaylandConfigure = false;
    bool m_xwaylandResizeConfigurePending = false;
    bool m_pointerSettling = false;
  };

} // namespace umbriel
