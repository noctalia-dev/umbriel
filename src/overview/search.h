#pragma once

#include <cstdint>
#include <optional>
#include <wayland-server-core.h>

namespace umbriel {

  class OverviewSearch {
  public:
    OverviewSearch(wl_display* display, wl_signal& keyboardFocus);
    ~OverviewSearch();
    OverviewSearch(const OverviewSearch&) = delete;
    OverviewSearch& operator=(const OverviewSearch&) = delete;

    bool start(uint32_t keysym);
    bool continueSearch(uint32_t keysym, bool shift);
    void reset() { m_started.reset(); }

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void onKeyboardFocus(wl_listener* listener, void* data);

    wl_global* m_global;
    wl_resource* m_shell = nullptr;
    wl_listener m_keyboardFocus{};
    bool m_enabled = false;
    std::optional<uint32_t> m_started;
  };

} // namespace umbriel
