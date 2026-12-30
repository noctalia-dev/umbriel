#pragma once

#include <wayland-server-core.h>

struct wl_display;
struct wlr_idle_inhibit_manager_v1;
struct wlr_idle_notifier_v1;

namespace umbriel {

  class SessionState;

  // Keeps the session from idling while a surface that asked for it is on screen.
  class IdleInhibitors {
  public:
    IdleInhibitors(wl_display* display, const SessionState& state);
    ~IdleInhibitors();

    IdleInhibitors(const IdleInhibitors&) = delete;
    IdleInhibitors& operator=(const IdleInhibitors&) = delete;

    // Decides again after a surface's visibility or the session's changed.
    void refresh();
    // What idle clients hear user activity through.
    wlr_idle_notifier_v1* notifier() const { return m_notifier; }

  private:
    struct Watch;

    static void onNewInhibitor(wl_listener* listener, void* data);
    static void onInhibitorDestroy(wl_listener* listener, void* data);

    const SessionState& m_state;
    wlr_idle_notifier_v1* m_notifier;
    wlr_idle_inhibit_manager_v1* m_manager;
    bool m_inhibited = false;
    wl_listener m_newInhibitor{};
  };

} // namespace umbriel
