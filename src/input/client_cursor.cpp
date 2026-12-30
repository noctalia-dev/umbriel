#include "input/client_cursor.h"

#include "input/cursor_image.h"
#include "input/xcursor_matcher.h"
#include "wlr.h"

#include <cstring>
#include <drm_fourcc.h>
#include <limits>
#include <utility>

namespace umbriel {

  ClientCursor::ClientCursor(CursorImage& image, std::function<bool(const wlr_surface*)> fromXwayland)
      : m_image(image), m_isXwayland(std::move(fromXwayland)) {
    m_ownerDestroy.notify = onOwnerDestroy;
    m_surfaceDestroy.notify = onSurfaceDestroy;
    m_clientCommit.notify = onClientCommit;
    m_commit.notify = onCommit;
  }

  ClientCursor::~ClientCursor() { forget(); }

  void ClientCursor::setSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY, wl_client* owner) {
    const bool sameSurface = m_known && surface != nullptr && surface == m_surface;
    const bool sameHotspot = sameSurface && hotspotX == m_hotspotX && hotspotY == m_hotspotY;
    const bool keepPromotion = sameHotspot && m_fromXwayland && !m_shape.empty();
    if (!sameSurface) {
      forget();
      m_known = true;
      m_owner = owner;
      if (owner != nullptr) {
        wl_client_add_destroy_listener(owner, &m_ownerDestroy);
      }
      m_surface = surface;
      if (surface != nullptr) {
        m_fromXwayland = m_isXwayland(surface);
        wl_signal_add(&surface->events.destroy, &m_surfaceDestroy);
        if (m_fromXwayland) {
          wl_signal_add(&surface->events.client_commit, &m_clientCommit);
          wl_signal_add(&surface->events.commit, &m_commit);
          if (surface->buffer != nullptr) {
            captureImage(&surface->buffer->base);
          }
        }
      }
    }
    m_hotspotX = hotspotX;
    m_hotspotY = hotspotY;
    // Xwayland may commit a static cursor before assigning it to the pointer.
    // Inspect that already-current buffer now; later animation and cursor
    // changes arrive through m_commit.
    if ((!sameSurface || !sameHotspot) && m_fromXwayland && !m_pixels.empty()) {
      handleCommit();
      if (m_image.overridden() || !m_shape.empty()) {
        return;
      }
    } else if (!sameHotspot) {
      m_shape.clear();
    }
    if (m_image.overridden()) {
      // Replayed when the override ends.
      return;
    }
    if (keepPromotion) {
      m_image.setNamed(m_shape.c_str());
      return;
    }
    m_image.setSurface(surface, hotspotX, hotspotY);
  }

  void ClientCursor::setShape(const char* name, wl_client* owner) {
    forget();
    m_known = true;
    m_owner = owner;
    if (owner != nullptr) {
      wl_client_add_destroy_listener(owner, &m_ownerDestroy);
    }
    m_shape = name;
    if (m_image.overridden()) {
      return;
    }
    m_image.setNamed(name);
  }

  void ClientCursor::apply() {
    if (!m_known) {
      m_image.setNamed("default");
      return;
    }
    if (!m_shape.empty()) {
      m_image.setNamed(m_shape.c_str());
      return;
    }
    m_image.setSurface(m_surface, m_hotspotX, m_hotspotY);
  }

  void ClientCursor::captureImage(wlr_buffer* buffer) {
    m_pixels.clear();
    m_imageWidth = 0;
    m_imageHeight = 0;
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
      m_pixels.resize(rowBytes * height);
      const auto* source = static_cast<const uint8_t*>(pixels);
      for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(
            m_pixels.data() + static_cast<size_t>(y) * rowBytes, source + static_cast<size_t>(y) * stride, rowBytes
        );
      }
      m_imageWidth = width;
      m_imageHeight = height;
    }
    wlr_buffer_end_data_ptr_access(buffer);
  }

  std::optional<std::string> ClientCursor::match() const {
    if (!m_fromXwayland
        || m_surface == nullptr
        || m_surface->current.scale != 1
        || m_surface->current.transform != WL_OUTPUT_TRANSFORM_NORMAL
        || m_surface->current.viewport.has_src
        || m_surface->current.viewport.has_dst
        || m_pixels.empty()
        || m_surface->current.width != static_cast<int>(m_imageWidth)
        || m_surface->current.height != static_cast<int>(m_imageHeight)
        || m_hotspotX < 0
        || m_hotspotY < 0) {
      return std::nullopt;
    }

    return matchXcursorManagerImage(
        m_image.theme(),
        {
            .width = m_imageWidth,
            .height = m_imageHeight,
            .hotspotX = static_cast<uint32_t>(m_hotspotX),
            .hotspotY = static_cast<uint32_t>(m_hotspotY),
            .pixels = m_pixels.data(),
            .stride = static_cast<size_t>(m_imageWidth) * sizeof(uint32_t),
        },
        m_shape
    );
  }

  void ClientCursor::finishFrame() const {
    if (m_surface == nullptr) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_surface_send_frame_done(m_surface, &now);
  }

  void ClientCursor::handleCommit() {
    const bool wasPromoted = !m_shape.empty();
    if (const std::optional<std::string> found = match()) {
      m_shape = *found;
      if (!m_image.overridden()) {
        m_image.setNamed(m_shape.c_str());
      }
      // Xwayland waits for this callback before committing an animated cursor's
      // next frame. wlroots no longer owns the source surface after promotion.
      finishFrame();
      return;
    }

    m_shape.clear();
    if (wasPromoted && !m_image.overridden()) {
      m_image.setSurface(m_surface, m_hotspotX, m_hotspotY);
    }
    // wlroots paces a visible raw surface. When Umbriel has detached it for a
    // compositor override or cursor hiding, complete Xwayland's callback here.
    if (m_image.overridden() || !m_image.visible()) {
      finishFrame();
    }
  }

  void ClientCursor::forget() {
    for (wl_listener* listener : {&m_ownerDestroy, &m_surfaceDestroy, &m_clientCommit, &m_commit}) {
      if (listener->link.next != nullptr) {
        wl_list_remove(&listener->link);
        listener->link = {};
      }
    }
    m_known = false;
    m_owner = nullptr;
    m_surface = nullptr;
    m_hotspotX = 0;
    m_hotspotY = 0;
    m_shape.clear();
    m_fromXwayland = false;
    m_pixels.clear();
    m_imageWidth = 0;
    m_imageHeight = 0;
  }

  void ClientCursor::onOwnerDestroy(wl_listener* listener, void* /*data*/) {
    ClientCursor* self;
    self = wl_container_of(listener, self, m_ownerDestroy);
    self->forget();
    if (!self->m_image.overridden()) {
      self->m_image.setNamed("default");
    }
  }

  void ClientCursor::onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ClientCursor* self;
    self = wl_container_of(listener, self, m_surfaceDestroy);
    const bool promoted = self->m_surface != nullptr && !self->m_shape.empty();
    self->forget();
    if (promoted && !self->m_image.overridden()) {
      self->m_image.setNamed("default");
    }
  }

  void ClientCursor::onClientCommit(wl_listener* listener, void* /*data*/) {
    ClientCursor* self;
    self = wl_container_of(listener, self, m_clientCommit);
    wlr_surface_state& pending = self->m_surface->pending;
    // Copy now: by the later commit signal wlroots may have reused an uploaded texture and released the source buffer.
    if ((pending.committed & WLR_SURFACE_STATE_BUFFER) != 0) {
      self->captureImage(pending.buffer);
    }
  }

  void ClientCursor::onCommit(wl_listener* listener, void* /*data*/) {
    ClientCursor* self;
    self = wl_container_of(listener, self, m_commit);
    self->m_hotspotX -= self->m_surface->current.dx;
    self->m_hotspotY -= self->m_surface->current.dy;
    self->handleCommit();
  }

  void ClientCursor::pointerFocusChanged(wlr_surface* newSurface) {
    if (newSurface != nullptr && m_owner != nullptr && wl_resource_get_client(newSurface->resource) == m_owner) {
      return;
    }
    forget();
    if (newSurface == nullptr && !m_image.overridden()) {
      m_image.setNamed("default");
    }
  }

#ifdef UMBRIEL_HARNESS
  std::string_view ClientCursor::sourceForTest() const {
    if (!m_known) {
      return "none";
    }
    if (!m_shape.empty()) {
      return "xcursor";
    }
    return m_surface != nullptr ? "surface" : "hidden";
  }
#endif

  void ClientCursor::rematch() { m_shape = match().value_or(std::string{}); }

} // namespace umbriel
