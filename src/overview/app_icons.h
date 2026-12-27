#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <list>
#include <string>
#include <vector>

struct wl_event_loop;
struct wl_event_source;
struct wlr_buffer;
struct _cairo_surface;

namespace umbriel {
  class Overview;
  class View;

  class AppIcons {
  public:
    AppIcons(Overview& overview, wl_event_loop* loop);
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
      // Queued for the helper or part of its running batch, so the entry must stay in the cache.
      bool loading = false;
      wlr_buffer* buffer = nullptr;
      ~Entry();
    };
    void request(Entry& entry);
    void scheduleBatch();
    // Runs the helper once for every queued entry. It replies in the same order.
    void startBatch();
    void endBatch();
    static int onReadable(int fd, uint32_t mask, void* data);
    Overview& m_overview;
    wl_event_loop* m_loop;
    std::list<Entry> m_entries;
    std::vector<Entry*> m_queue;
    wl_event_source* m_batchIdle = nullptr;
    std::vector<Entry*> m_batch;
    size_t m_batchNext = 0;
    wl_event_source* m_source = nullptr;
    int m_pipe = -1;
    // The icon being received.
    _cairo_surface* m_surface = nullptr;
    size_t m_received = 0;
    bool m_warnedMissing = false;
  };
} // namespace umbriel
