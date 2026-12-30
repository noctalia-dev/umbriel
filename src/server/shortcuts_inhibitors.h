#pragma once

#include "input/shortcuts_inhibit.h"

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_keyboard_shortcuts_inhibitor_v1;
struct wlr_surface;

namespace umbriel {
  class Server;

  // Whether the focused surface receives keys that would otherwise run a bind, because its client asked for them or the
  // user turned that on by hand.
  class ShortcutsInhibitors {
  public:
    explicit ShortcutsInhibitors(Server& server);
    ~ShortcutsInhibitors();

    ShortcutsInhibitors(const ShortcutsInhibitors&) = delete;
    ShortcutsInhibitors& operator=(const ShortcutsInhibitors&) = delete;

    [[nodiscard]] bool connect(wl_display* display);
    void disconnect();
    void clearManual();

    bool active() const;
    bool toggle();
    // Reconcile existing client inhibitors after a window's rule or the user's override changes.
    void refresh();

  private:
    struct Watch {
      ShortcutsInhibitors* owner = nullptr;
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
      // Preserve the user's manual deactivation while a rule temporarily prevents client inhibition.
      bool requestedActive = true;
      wl_listener destroy{};
    };

    static void onNew(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    bool allowedFor(wlr_surface* surface) const;

    Server& m_server;
    std::vector<std::unique_ptr<Watch>> m_watches;
    ManualShortcutsInhibit m_manual;
    wl_listener m_new{};
  };

} // namespace umbriel
