#include "view/view_icon.h"

#include "overview/overview.h"
#include "view/toplevel_icon_protocol.h"
#include "view/view.h"
#include "wlr.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#include "xwayland/wm_icon.h"
#include "xwayland/xwayland.h"
#endif

#include <cstdint>
#include <cstring>
#include <drm_fourcc.h>
#include <limits>
#include <optional>
#include <span>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    // Allocates a memfd of `height` rows of `width` 32-bit pixels for an icon observer and lets `fill` write them,
    // row by row without padding.
    template <typename Fill>
    std::optional<ViewIcon::ExportedShm>
    exportIconPixels(uint32_t width, uint32_t height, uint32_t format, const Fill& fill) {
      const size_t rowBytes = static_cast<size_t>(width) * sizeof(uint32_t);
      const bool sizeValid = rowBytes > 0
          && rowBytes <= std::numeric_limits<uint32_t>::max()
          && static_cast<size_t>(height) <= std::numeric_limits<size_t>::max() / rowBytes;
      if (!sizeValid) {
        return std::nullopt;
      }
      const size_t totalBytes = rowBytes * static_cast<size_t>(height);
      const int fd = memfd_create("umbriel-toplevel-icon", MFD_CLOEXEC);
      if (fd < 0) {
        return std::nullopt;
      }
      if (ftruncate(fd, static_cast<off_t>(totalBytes)) != 0) {
        ::close(fd);
        return std::nullopt;
      }
      void* mapped = mmap(nullptr, totalBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (mapped == MAP_FAILED) {
        ::close(fd);
        return std::nullopt;
      }
      fill(std::span<uint32_t>(static_cast<uint32_t*>(mapped), totalBytes / sizeof(uint32_t)));
      munmap(mapped, totalBytes);
      return ViewIcon::ExportedShm{
          .fd = fd,
          .width = width,
          .height = height,
          .stride = static_cast<uint32_t>(rowBytes),
          .format = format,
      };
    }
  } // namespace

  ViewIcon::ViewIcon(View& view, Overview& overview, ToplevelIconProtocol& icons)
      : m_view(view), m_overview(overview), m_icons(icons) {}

  ViewIcon::~ViewIcon() {
    for (wlr_xdg_toplevel_icon_v1* icon : {m_xdgIcon, m_pending}) {
      if (icon != nullptr) {
        wlr_xdg_toplevel_icon_v1_unref(icon);
      }
    }
  }

  const wlr_xdg_toplevel_icon_v1_buffer* ViewIcon::bestBuffer(const wlr_xdg_toplevel_icon_v1* icon) {
    if (icon == nullptr || wl_list_empty(&icon->buffers) != 0) {
      return nullptr;
    }
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = nullptr;
    uint64_t bestPixels = 0;
    wlr_xdg_toplevel_icon_v1_buffer* entry = nullptr;
    wl_list_for_each(entry, &icon->buffers, link) {
      if (entry->buffer == nullptr || entry->buffer->width <= 0 || entry->buffer->height <= 0 || entry->scale <= 0) {
        continue;
      }
      const uint64_t pixels =
          static_cast<uint64_t>(entry->buffer->width) * static_cast<uint64_t>(entry->buffer->height);
      if (bestEntry == nullptr || pixels > bestPixels) {
        bestEntry = entry;
        bestPixels = pixels;
      }
    }
    return bestEntry;
  }

  void ViewIcon::stage(wlr_xdg_toplevel_icon_v1* icon) {
    if (m_pending != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_pending);
      m_pending = nullptr;
    }
    if (icon != nullptr) {
      m_pending = wlr_xdg_toplevel_icon_v1_ref(icon);
    }
    m_hasPending = true;
  }

  void ViewIcon::applyPending() {
    if (!m_hasPending) {
      return;
    }
    m_hasPending = false;
    wlr_xdg_toplevel_icon_v1* pending = std::exchange(m_pending, nullptr);

    if (m_xdgIcon != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_xdgIcon);
      m_xdgIcon = nullptr;
    }
    m_name.clear();

    if (pending != nullptr) {
      if (pending->name != nullptr) {
        m_name = pending->name;
      }
      if (wl_list_empty(&pending->buffers) == 0) {
        m_xdgIcon = pending;
        pending = nullptr;
      }
      if (pending != nullptr) {
        wlr_xdg_toplevel_icon_v1_unref(pending);
      }
    }

    notifyChanged();
  }

#if UMBRIEL_HAS_XWAYLAND
  void ViewIcon::syncXwayland() {
    const XwaylandRole& xwayland = *m_view.role().xwayland();
    // Only the size is kept. The pixels stay with the X server until an observer requests them.
    const Xwayland::WmIconProperty property = xwayland.server().readWmIcon(xwayland.xsurface());
    const std::vector<WmIconImage> images = parseWmIcon(property.values);
    std::optional<WmIconSize> size;
    if (const WmIconImage* image = largestWmIconImage(images); image != nullptr) {
      size = WmIconSize{.width = image->width, .height = image->height};
    }
    // Every change of a set icon is announced, since an icon of the same size can still have new pixels.
    if (!size.has_value() && !m_xwaylandSize.has_value()) {
      return;
    }
    m_xwaylandSize = size;
    notifyChanged();
  }
#endif

  void ViewIcon::notifyChanged() {
    static uint64_t nextSerial = 0;
    m_serial = ++nextSerial;
    m_overview.refreshAppIcons(&m_view);
    m_icons.notifyViewIconChanged(m_view);
  }

  std::optional<ViewIcon::BufferInfo> ViewIcon::bufferInfo() const {
#if UMBRIEL_HAS_XWAYLAND
    if (m_xwaylandSize.has_value()) {
      return BufferInfo{
          .width = m_xwaylandSize->width,
          .height = m_xwaylandSize->height,
          .scale = 1,
          .format = DRM_FORMAT_ARGB8888,
      };
    }
#endif
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = bestBuffer(m_xdgIcon);
    if (bestEntry == nullptr) {
      return std::nullopt;
    }
    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(
            bestEntry->buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &stride
        )) {
      return std::nullopt;
    }
    const bool supported = (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)
        && pixels != nullptr
        && stride >= static_cast<size_t>(bestEntry->buffer->width) * sizeof(uint32_t);
    wlr_buffer_end_data_ptr_access(bestEntry->buffer);
    if (!supported) {
      return std::nullopt;
    }
    return BufferInfo{
        .width = static_cast<uint32_t>(bestEntry->buffer->width),
        .height = static_cast<uint32_t>(bestEntry->buffer->height),
        .scale = static_cast<uint32_t>(bestEntry->scale),
        .format = format,
    };
  }

  std::optional<ViewIcon::ExportedShm> ViewIcon::exportShm() const {
#if UMBRIEL_HAS_XWAYLAND
    if (m_xwaylandSize.has_value()) {
      const XwaylandRole& xwayland = *m_view.role().xwayland();
      // Read again rather than kept: a request costs one bounded round trip, an icon change none beyond its size.
      const Xwayland::WmIconProperty property = xwayland.server().readWmIcon(xwayland.xsurface());
      const std::vector<WmIconImage> images = parseWmIcon(property.values);
      const WmIconImage* image = largestWmIconImage(images);
      if (image == nullptr) {
        return std::nullopt;
      }
      return exportIconPixels(image->width, image->height, DRM_FORMAT_ARGB8888, [image](std::span<uint32_t> out) {
        premultiplyWmIcon(image->argb, out);
      });
    }
#endif
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = bestBuffer(m_xdgIcon);
    if (bestEntry == nullptr) {
      return std::nullopt;
    }
    wlr_buffer* buffer = bestEntry->buffer;
    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t srcStride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &srcStride)) {
      return std::nullopt;
    }
    std::optional<ExportedShm> result;
    const auto width = static_cast<uint32_t>(buffer->width);
    const auto height = static_cast<uint32_t>(buffer->height);
    const size_t rowBytes = static_cast<size_t>(width) * sizeof(uint32_t);
    if ((format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)
        && pixels != nullptr
        && srcStride >= rowBytes) {
      const auto* src = static_cast<const uint8_t*>(pixels);
      result = exportIconPixels(width, height, format, [&](std::span<uint32_t> out) {
        for (uint32_t y = 0; y < height; ++y) {
          std::memcpy(
              out.subspan(static_cast<size_t>(y) * width).data(), src + static_cast<size_t>(y) * srcStride, rowBytes
          );
        }
      });
    }
    wlr_buffer_end_data_ptr_access(buffer);
    return result;
  }

} // namespace umbriel
