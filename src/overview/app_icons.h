#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <string>

struct wl_event_loop;
struct wl_event_source;
struct wlr_buffer;
struct _cairo_surface;

namespace umbriel {
  class View;

  class AppIcons {
  public:
    // `loaded` runs once an icon that a lookup had to leave out can be had.
    AppIcons(wl_event_loop* loop, std::function<void()> loaded);
    ~AppIcons();
    AppIcons(const AppIcons&) = delete;
    AppIcons& operator=(const AppIcons&) = delete;

    // Borrowed until the next lookup. A scene buffer takes its own lock.
    wlr_buffer* get(View& view, int size, bool colorize);

  private:
    using Clock = std::chrono::steady_clock;
    struct Entry {
      std::string app;
      std::string name;
      uint64_t serial;
      int size;
      std::array<float, 4> tint;
      Clock::time_point lastUsed;
      // Set for icons from the helper, whose theme can change without notice.
      Clock::time_point requested = Clock::time_point::max();
      wlr_buffer* buffer = nullptr;
      ~Entry();
    };
    void start(Entry& entry);
    static int onReadable(int fd, uint32_t mask, void* data);
    void finish(bool complete);
    wl_event_loop* m_loop;
    std::function<void()> m_loaded;
    std::list<Entry> m_entries;
    Entry* m_pending = nullptr;
    wl_event_source* m_source = nullptr;
    int m_pipe = -1;
    _cairo_surface* m_surface = nullptr;
    size_t m_received = 0;
    bool m_warnedMissing = false;
  };
} // namespace umbriel
