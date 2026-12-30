#include "config/config.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "input/xcursor_matcher.h"
#include "server/server.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cstring>
#include <drm_fourcc.h>

namespace umbriel {

  void Cursor::setCursorSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY, wl_client* owner) {
    const bool sameSurface = m_clientCursorKnown && surface != nullptr && surface == m_clientCursorSurface;
    const bool sameHotspot = sameSurface && hotspotX == m_clientCursorHotspotX && hotspotY == m_clientCursorHotspotY;
    const bool keepPromotion = sameHotspot && m_clientCursorFromXwayland && !m_clientCursorShape.empty();
    if (!sameSurface) {
      forgetClientCursor();
      m_clientCursorKnown = true;
      m_clientCursorOwner = owner;
      if (owner != nullptr) {
        wl_client_add_destroy_listener(owner, &m_clientCursorOwnerDestroy);
      }
      m_clientCursorSurface = surface;
      if (surface != nullptr) {
        Xwayland* xwayland = m_server->xwayland();
        m_clientCursorFromXwayland = xwayland != nullptr && xwayland->ownsSurface(surface);
        wl_signal_add(&surface->events.destroy, &m_clientCursorDestroy);
        if (m_clientCursorFromXwayland) {
          wl_signal_add(&surface->events.client_commit, &m_clientCursorClientCommit);
          wl_signal_add(&surface->events.commit, &m_clientCursorCommit);
          if (surface->buffer != nullptr) {
            captureXwaylandCursorImage(&surface->buffer->base);
          }
        }
      }
    }
    m_clientCursorHotspotX = hotspotX;
    m_clientCursorHotspotY = hotspotY;
    // Xwayland may commit a static cursor before assigning it to the pointer.
    // Inspect that already-current buffer now; later animation and cursor
    // changes arrive through m_clientCursorCommit.
    if ((!sameSurface || !sameHotspot) && m_clientCursorFromXwayland && !m_clientCursorPixels.empty()) {
      handleClientCursorCommit();
      if (m_compositorOwnsCursor || !m_clientCursorShape.empty()) {
        return;
      }
    } else if (!sameHotspot) {
      m_clientCursorShape.clear();
    }
    if (m_compositorOwnsCursor) {
      // Replayed when the override ends.
      return;
    }
    if (keepPromotion) {
      setXcursor(m_clientCursorShape.c_str());
      return;
    }
    if (!m_cursorHidden) {
      wlr_cursor_set_surface(m_cursor, surface, hotspotX, hotspotY);
    }
    m_activeXcursorManager = nullptr;
    m_activeXcursorName.clear();
  }

  void Cursor::setCursorShape(const char* name, wl_client* owner) {
    forgetClientCursor();
    m_clientCursorKnown = true;
    m_clientCursorOwner = owner;
    if (owner != nullptr) {
      wl_client_add_destroy_listener(owner, &m_clientCursorOwnerDestroy);
    }
    m_clientCursorShape = name;
    if (m_compositorOwnsCursor) {
      return;
    }
    setXcursor(name);
  }

  void Cursor::applyClientCursor() {
    if (!m_clientCursorKnown) {
      setXcursor("default");
      return;
    }
    if (!m_clientCursorShape.empty()) {
      setXcursor(m_clientCursorShape.c_str());
      return;
    }
    if (!m_cursorHidden) {
      wlr_cursor_set_surface(m_cursor, m_clientCursorSurface, m_clientCursorHotspotX, m_clientCursorHotspotY);
    }
    m_activeXcursorManager = nullptr;
    m_activeXcursorName.clear();
  }

  void Cursor::captureXwaylandCursorImage(wlr_buffer* buffer) {
    m_clientCursorPixels.clear();
    m_clientCursorImageWidth = 0;
    m_clientCursorImageHeight = 0;
    if (buffer == nullptr || buffer->width <= 0 || buffer->height <= 0) {
      return;
    }

    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &stride)) {
      return;
    }

    constexpr size_t kBytesPerPixel = sizeof(uint32_t);
    const auto width = static_cast<uint32_t>(buffer->width);
    const auto height = static_cast<uint32_t>(buffer->height);
    const size_t rowBytes = static_cast<size_t>(width) * kBytesPerPixel;
    const bool sizeOverflows = rowBytes == 0 || height > std::numeric_limits<size_t>::max() / rowBytes;
    if (format == DRM_FORMAT_ARGB8888 && pixels != nullptr && stride >= rowBytes && !sizeOverflows) {
      m_clientCursorPixels.resize(rowBytes * height);
      const auto* source = static_cast<const uint8_t*>(pixels);
      for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(
            m_clientCursorPixels.data() + static_cast<size_t>(y) * rowBytes, source + static_cast<size_t>(y) * stride,
            rowBytes
        );
      }
      m_clientCursorImageWidth = width;
      m_clientCursorImageHeight = height;
    }
    wlr_buffer_end_data_ptr_access(buffer);
  }

  std::optional<std::string> Cursor::matchXwaylandCursor() const {
    if (!m_clientCursorFromXwayland
        || m_clientCursorSurface == nullptr
        || m_clientCursorSurface->current.scale != 1
        || m_clientCursorSurface->current.transform != WL_OUTPUT_TRANSFORM_NORMAL
        || m_clientCursorSurface->current.viewport.has_src
        || m_clientCursorSurface->current.viewport.has_dst
        || m_clientCursorPixels.empty()
        || m_clientCursorSurface->current.width != static_cast<int>(m_clientCursorImageWidth)
        || m_clientCursorSurface->current.height != static_cast<int>(m_clientCursorImageHeight)
        || m_clientCursorHotspotX < 0
        || m_clientCursorHotspotY < 0) {
      return std::nullopt;
    }

    return matchXcursorManagerImage(
        m_xcursorManager,
        {
            .width = m_clientCursorImageWidth,
            .height = m_clientCursorImageHeight,
            .hotspotX = static_cast<uint32_t>(m_clientCursorHotspotX),
            .hotspotY = static_cast<uint32_t>(m_clientCursorHotspotY),
            .pixels = m_clientCursorPixels.data(),
            .stride = static_cast<size_t>(m_clientCursorImageWidth) * sizeof(uint32_t),
        },
        m_clientCursorShape
    );
  }

  void Cursor::finishClientCursorFrame() const {
    if (m_clientCursorSurface == nullptr) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_surface_send_frame_done(m_clientCursorSurface, &now);
  }

  void Cursor::handleClientCursorCommit() {
    const bool wasPromoted = !m_clientCursorShape.empty();
    if (const std::optional<std::string> match = matchXwaylandCursor()) {
      m_clientCursorShape = *match;
      if (!m_compositorOwnsCursor) {
        setXcursor(m_clientCursorShape.c_str());
      }
      // Xwayland waits for this callback before committing an animated cursor's
      // next frame. wlroots no longer owns the source surface after promotion.
      finishClientCursorFrame();
      return;
    }

    m_clientCursorShape.clear();
    if (!m_compositorOwnsCursor) {
      if (wasPromoted && !m_cursorHidden) {
        wlr_cursor_set_surface(m_cursor, m_clientCursorSurface, m_clientCursorHotspotX, m_clientCursorHotspotY);
      }
      m_activeXcursorManager = nullptr;
      m_activeXcursorName.clear();
    }
    // wlroots paces a visible raw surface. When Umbriel has detached it for a
    // compositor override or cursor hiding, complete Xwayland's callback here.
    if (m_compositorOwnsCursor || m_cursorHidden) {
      finishClientCursorFrame();
    }
  }

  void Cursor::forgetClientCursor() {
    if (m_clientCursorOwnerDestroy.link.next != nullptr) {
      wl_list_remove(&m_clientCursorOwnerDestroy.link);
      m_clientCursorOwnerDestroy.link.next = nullptr;
    }
    if (m_clientCursorDestroy.link.next != nullptr) {
      wl_list_remove(&m_clientCursorDestroy.link);
      m_clientCursorDestroy.link.next = nullptr;
    }
    if (m_clientCursorClientCommit.link.next != nullptr) {
      wl_list_remove(&m_clientCursorClientCommit.link);
      m_clientCursorClientCommit.link.next = nullptr;
    }
    if (m_clientCursorCommit.link.next != nullptr) {
      wl_list_remove(&m_clientCursorCommit.link);
      m_clientCursorCommit.link.next = nullptr;
    }
    m_clientCursorKnown = false;
    m_clientCursorOwner = nullptr;
    m_clientCursorSurface = nullptr;
    m_clientCursorHotspotX = 0;
    m_clientCursorHotspotY = 0;
    m_clientCursorShape.clear();
    m_clientCursorFromXwayland = false;
    m_clientCursorPixels.clear();
    m_clientCursorImageWidth = 0;
    m_clientCursorImageHeight = 0;
  }

  void Cursor::onClientCursorOwnerDestroy(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_clientCursorOwnerDestroy);
    self->forgetClientCursor();
    if (!self->m_compositorOwnsCursor) {
      self->setXcursor("default");
    }
  }

  void Cursor::onClientCursorDestroy(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_clientCursorDestroy);
    const bool promoted = self->m_clientCursorSurface != nullptr && !self->m_clientCursorShape.empty();
    self->forgetClientCursor();
    if (promoted && !self->m_compositorOwnsCursor) {
      self->setXcursor("default");
    }
  }

  void Cursor::onClientCursorClientCommit(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_clientCursorClientCommit);
    wlr_surface_state& pending = self->m_clientCursorSurface->pending;
    // Copy now: by the later commit signal wlroots may have reused an uploaded texture and released the source buffer.
    if ((pending.committed & WLR_SURFACE_STATE_BUFFER) != 0) {
      self->captureXwaylandCursorImage(pending.buffer);
    }
  }

  void Cursor::onClientCursorCommit(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_clientCursorCommit);
    self->m_clientCursorHotspotX -= self->m_clientCursorSurface->current.dx;
    self->m_clientCursorHotspotY -= self->m_clientCursorSurface->current.dy;
    self->handleClientCursorCommit();
  }

  void Cursor::notePointerFocusChange(wlr_surface* newSurface) {
    if (newSurface != nullptr
        && m_clientCursorOwner != nullptr
        && wl_resource_get_client(newSurface->resource) == m_clientCursorOwner) {
      return;
    }
    forgetClientCursor();
    if (newSurface == nullptr && !m_compositorOwnsCursor) {
      setXcursor("default");
    }
  }

  void Cursor::setXcursor(const char* name) {
    if (!m_cursorHidden) {
      if (m_compositorOwnsCursor && name[0] == '\0') {
        // The picker draws its own cursor, including after a theme reload.
        wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
      } else {
        wlr_cursor_set_xcursor(m_cursor, m_xcursorManager, name);
      }
    }
    m_activeXcursorManager = m_xcursorManager;
    m_activeXcursorName = name;
  }

#ifdef UMBRIEL_HARNESS
  std::string_view Cursor::clientCursorSourceForTest() const {
    if (!m_clientCursorKnown) {
      return "none";
    }
    if (!m_clientCursorShape.empty()) {
      return "xcursor";
    }
    return m_clientCursorSurface != nullptr ? "surface" : "hidden";
  }

  std::optional<Cursor::RenderedCursorStateForTest> Cursor::renderedCursorStateForTest() const {
    wlr_output* output = wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y);
    if (output == nullptr) {
      return std::nullopt;
    }

    wlr_output_cursor* outputCursor = nullptr;
    wl_list_for_each(outputCursor, &output->cursors, link) {
      if (outputCursor->enabled && outputCursor->visible && outputCursor->texture != nullptr) {
        return RenderedCursorStateForTest{
            .textureWidth = outputCursor->texture->width,
            .textureHeight = outputCursor->texture->height,
            .renderWidth = outputCursor->width,
            .renderHeight = outputCursor->height,
        };
      }
    }
    return std::nullopt;
  }
#endif

  void Cursor::setCompositorCursor(const char* name) {
    if (name == nullptr) {
      if (m_compositorOwnsCursor) {
        restoreClientCursor();
      }
      return;
    }
    if (m_compositorOwnsCursor && m_compositorCursorName == name) {
      return;
    }
    m_compositorOwnsCursor = true;
    m_compositorCursorName = name;
    setXcursor(name);
  }

  void Cursor::restoreClientCursor() {
    m_compositorOwnsCursor = false;
    m_compositorCursorName.clear();
    applyClientCursor();
    refreshPointerFocus();
  }

} // namespace umbriel
