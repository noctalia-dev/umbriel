#include "overview/app_icons.h"

#include "config/config.h"
#include "core/fdlimit.h"
#include "core/log.h"
#include "core/process.h"
#include "overview/overview.h"
#include "scene/cairo_buffer.h"
#include "view/view.h"

extern "C" {
#include <wlr/types/wlr_buffer.h>
}

#include <algorithm>
#include <cerrno>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-server-core.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("overview");
    constexpr const char* kHelper = "umbriel-app-icon";
    constexpr auto kRefreshInterval = std::chrono::seconds(10);

    std::string_view themeKey(std::string_view key) {
      return key.size() <= 255 && !key.contains('/') && key != "." && key != ".." ? key : std::string_view{};
    }

    wlr_buffer* iconBuffer(cairo_surface_t* surface, const std::array<float, 4>& tint) {
      if (tint[3] > 0) {
        // Keep internal contrast even for fully opaque, square app icons.
        cairo_surface_flush(surface);
        auto* pixels = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(surface));
        const int count = cairo_image_surface_get_width(surface) * cairo_image_surface_get_height(surface);
        for (int i = 0; i < count; ++i) {
          const uint32_t argb = pixels[i];
          const uint32_t alpha = argb >> 24;
          const uint32_t luma = (54 * ((argb >> 16) & 255) + 183 * ((argb >> 8) & 255) + 19 * (argb & 255)) >> 8;
          const float level = 0.45F * alpha + 0.55F * std::min(alpha, luma);
          pixels[i] = (alpha << 24)
              | (static_cast<uint32_t>(level * tint[0]) << 16)
              | (static_cast<uint32_t>(level * tint[1]) << 8)
              | static_cast<uint32_t>(level * tint[2]);
        }
        cairo_surface_mark_dirty(surface);
      }
      return createCairoBuffer(surface);
    }

    cairo_surface_t* nativeIcon(View& view, int size) {
      const auto info = view.iconBufferInfo();
      if (!info || info->width > 1024 || info->height > 1024) {
        return nullptr;
      }
      const auto icon = view.exportIconShm();
      if (!icon) {
        return nullptr;
      }
      const size_t length = static_cast<size_t>(icon->height) * icon->stride;
      void* data = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, icon->fd, 0);
      close(icon->fd);
      if (data == MAP_FAILED) {
        return nullptr;
      }
      const auto format = icon->format == DRM_FORMAT_ARGB8888 ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24;
      cairo_surface_t* source = cairo_image_surface_create_for_data(
          static_cast<unsigned char*>(data), format, icon->width, icon->height, icon->stride
      );
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
      cairo_t* cr = cairo_create(surface);
      double scale = static_cast<double>(size) / std::max(icon->width, icon->height);
      cairo_translate(cr, (size - scale * icon->width) / 2, (size - scale * icon->height) / 2);
      cairo_scale(cr, scale, scale);
      cairo_set_source_surface(cr, source, 0, 0);
      cairo_paint(cr);
      const bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
      cairo_destroy(cr);
      cairo_surface_destroy(source);
      munmap(data, length);
      if (!ok) {
        cairo_surface_destroy(surface);
        return nullptr;
      }
      return surface;
    }
  } // namespace

  AppIcons::AppIcons(Overview& overview, wl_event_loop* loop) : m_overview(overview), m_loop(loop) {}

  AppIcons::~AppIcons() {
    if (m_pending) {
      finish(false);
    }
  }

  AppIcons::Entry::~Entry() {
    if (buffer) {
      wlr_buffer_drop(buffer);
    }
  }

  wlr_buffer* AppIcons::get(View& view, int size, bool colorize) {
    size = std::clamp(size, 1, 256);
    const char* id = view.appId();
    const auto app = themeKey(id ? id : "");
    // Only a rule may name a file. A client's path is dropped by themeKey.
    const auto& ruleIcon = view.ruleIcon();
    const auto name = ruleIcon ? std::string_view(*ruleIcon) : themeKey(view.iconName());
    const auto serial = ruleIcon ? 0 : view.iconSerial();
    const auto tint = colorize ? config().colors.textPrimary : std::array<float, 4>{};
    const auto now = Clock::now();
    auto match = std::ranges::find_if(m_entries, [&](const Entry& entry) {
      return serial == entry.serial
          && size == entry.size
          && tint == entry.tint
          && app == entry.app
          && name == entry.name;
    });
    if (match != m_entries.end()) {
      match->lastUsed = now;
      m_entries.splice(m_entries.begin(), m_entries, match);
      // Keep showing the current icon, or its absence, until the helper replies.
      if (!m_pending && now > match->requested && now - match->requested >= kRefreshInterval) {
        start(*match);
      }
      return match->buffer;
    }
    // Don't let a refresh of more cards than fit in cache continually evict and request the same icons.
    if (m_entries.size() >= 128) {
      if (&m_entries.back() == m_pending || now - m_entries.back().lastUsed < std::chrono::seconds(1)) {
        return nullptr;
      }
      m_entries.pop_back();
    }
    cairo_surface_t* native = serial ? nativeIcon(view, size) : nullptr;
    // A completion refreshes visible cards, so the next lookup only runs if it's still needed.
    if (!native && m_pending) {
      return nullptr;
    }
    auto& entry = m_entries.emplace_front(std::string(app), std::string(name), serial, size, tint, now);
    if (native) {
      entry.buffer = iconBuffer(native, tint);
    } else {
      start(entry);
    }
    return entry.buffer;
  }

  void AppIcons::start(Entry& entry) {
    entry.requested = Clock::now();
    if (resolveExecutable(kHelper).empty()) {
      if (!m_warnedMissing) {
        kLog.warn("{} not found on PATH; only icons supplied by windows are shown", kHelper);
        m_warnedMissing = true;
      }
      return;
    }
    int pipeFds[2];
    if (pipe2(pipeFds, O_CLOEXEC) != 0) {
      return;
    }
    const auto size = std::to_string(entry.size);
    const pid_t child = fork();
    if (child == 0) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      if (dup2(pipeFds[1], STDOUT_FILENO) < 0 || !closeChildFileDescriptors()) {
        _exit(1);
      }
      alarm(5);
      execlp(kHelper, kHelper, size.c_str(), entry.app.c_str(), entry.name.c_str(), nullptr);
      _exit(1);
    }
    close(pipeFds[1]);
    if (child < 0 || fcntl(pipeFds[0], F_SETFL, O_NONBLOCK) < 0) {
      close(pipeFds[0]);
      return;
    }
    m_source = wl_event_loop_add_fd(m_loop, pipeFds[0], WL_EVENT_READABLE, onReadable, this);
    if (!m_source) {
      close(pipeFds[0]);
      return;
    }
    m_pipe = pipeFds[0];
    m_pending = &entry;
    m_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, entry.size, entry.size);
    if (cairo_surface_status(m_surface) != CAIRO_STATUS_SUCCESS) {
      finish(false);
      return;
    }
    m_received = 0;
  }

  int AppIcons::onReadable(int fd, uint32_t, void* data) {
    auto& self = *static_cast<AppIcons*>(data);
    auto* pixels = cairo_image_surface_get_data(self.m_surface);
    const size_t total = sizeof(uint32_t) * self.m_pending->size * self.m_pending->size;
    while (self.m_received < total) {
      const ssize_t count = read(fd, pixels + self.m_received, total - self.m_received);
      if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
        return 0;
      }
      if (count <= 0) {
        break;
      }
      self.m_received += static_cast<size_t>(count);
    }
    self.finish(self.m_received == total);
    self.m_overview.refreshAppIcons();
    return 0;
  }

  void AppIcons::finish(bool complete) {
    wl_event_source_remove(m_source);
    close(m_pipe);
    if (complete) {
      cairo_surface_mark_dirty(m_surface);
      if (auto* buffer = iconBuffer(m_surface, m_pending->tint)) {
        if (m_pending->buffer) {
          wlr_buffer_drop(m_pending->buffer);
        }
        m_pending->buffer = buffer;
      }
    } else {
      cairo_surface_destroy(m_surface);
    }
    m_pending = nullptr;
  }
} // namespace umbriel
