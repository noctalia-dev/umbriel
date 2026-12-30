#include "xwayland/managed_geometry.h"

#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace umbriel {

  void ManagedXwaylandGeometry::reset(int width, int height) {
    *this = {};
    m_requested = {.width = width, .height = height};
  }

  int ManagedXwaylandGeometry::toLayout(int length) const {
    return m_scale == 1.0 ? length : static_cast<int>(std::lround(length / m_scale));
  }

  void ManagedXwaylandGeometry::noteRequest(const wlr_xwayland_surface_configure_event& event) {
    if ((event.mask & XCB_CONFIG_WINDOW_WIDTH) != 0) {
      m_requested.width = event.width;
    }
    if ((event.mask & XCB_CONFIG_WINDOW_HEIGHT) != 0) {
      m_requested.height = event.height;
    }
  }

  void ManagedXwaylandGeometry::noteFullscreenRequest(
      const wlr_xwayland_surface_configure_event& event, const XwaylandRegion& region
  ) {
    const int width = (event.mask & XCB_CONFIG_WINDOW_WIDTH) != 0 ? event.width : m_configured.width;
    const int height = (event.mask & XCB_CONFIG_WINDOW_HEIGHT) != 0 ? event.height : m_configured.height;
    const int x = (event.mask & XCB_CONFIG_WINDOW_X) != 0 ? event.x : m_configured.x;
    const int y = (event.mask & XCB_CONFIG_WINDOW_Y) != 0 ? event.y : m_configured.y;
    const int fullWidth = region.toXWidth(m_scheduled.width);
    const int fullHeight = region.toXHeight(m_scheduled.height);
    const bool emulated = x == m_configured.x
        && y == m_configured.y
        && width > 0
        && height > 0
        && width <= fullWidth
        && height <= fullHeight
        && (width != fullWidth || height != fullHeight);
    m_emulated = emulated ? std::optional<Size>({.width = width, .height = height}) : std::nullopt;
  }

  void ManagedXwaylandGeometry::adopt(Size size, Size actual) {
    m_scheduled = size;
    m_configured.width = actual.width;
    m_configured.height = actual.height;
  }

  ManagedXwaylandGeometry::Size
  ManagedXwaylandGeometry::sizeFor(const Placement& placement, const XwaylandBox& inflated) const {
    if (placement.fixed) {
      return *placement.fixed;
    }
    if (placement.fullscreen && m_emulated) {
      return *m_emulated;
    }
    // An axis the compositor leaves to the client keeps the size the X window has.
    Size size = placement.actual;
    // The client's own pixels stand while they mean the scheduled layout size: a fractional scale does not always
    // convert back to them, and a client that insists on its size would ask forever. A whole output stays exact.
    // Covered by protocol/xwayland_scaled_size.
    const XwaylandBox requested = contentBoxFromSurface(m_requested.width, m_requested.height, placement.extents);
    if (m_scheduled.width > 0) {
      const bool own =
          m_scheduled.width != placement.region.layout.width && toLayout(requested.width) == m_scheduled.width;
      size.width = own ? m_requested.width : inflated.width;
    }
    if (m_scheduled.height > 0) {
      const bool own =
          m_scheduled.height != placement.region.layout.height && toLayout(requested.height) == m_scheduled.height;
      size.height = own ? m_requested.height : inflated.height;
    }
    return size;
  }

  std::optional<ManagedXwaylandGeometry::Configured> ManagedXwaylandGeometry::next(const Placement& placement) {
    const XwaylandBox inflated = inflateConfigureForExtents(
        placement.x, placement.y, placement.region.toXWidth(m_scheduled.width),
        placement.region.toXHeight(m_scheduled.height), placement.extents
    );
    // X11 geometry is 16-bit: coordinates are signed, sizes unsigned and nonzero.
    constexpr int kMinCoordinate = std::numeric_limits<int16_t>::min();
    constexpr int kMaxCoordinate = std::numeric_limits<int16_t>::max();
    constexpr int kMaxSize = std::numeric_limits<uint16_t>::max();
    const Size size = sizeFor(placement, inflated);
    Configured next{
        .x = std::clamp(placement.fullscreen ? placement.x : inflated.x, kMinCoordinate, kMaxCoordinate),
        .y = std::clamp(placement.fullscreen ? placement.y : inflated.y, kMinCoordinate, kMaxCoordinate),
        .width = std::clamp(size.width, 1, kMaxSize),
        .height = std::clamp(size.height, 1, kMaxSize),
    };
    if (placement.moving && !placement.fullscreen && placed()) {
      next.x = m_configured.x;
      next.y = m_configured.y;
    }
    if (next == m_configured) {
      return std::nullopt;
    }
    m_configured = next;
    return next;
  }

} // namespace umbriel
