#pragma once

#include "core/session_context.h"
#include "input/shortcuts_inhibit.h"

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_keyboard_shortcuts_inhibitor_v1;
struct wlr_surface;

namespace umbriel {

  // Whether the focused surface receives keys that would otherwise run a bind, because its client asked for them or the
  // user turned that on by hand.
  class ShortcutsInhibitors {
  public:
    explicit ShortcutsInhibitors(SessionContext session);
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
      Watch() = default;
      ~Watch() { wl_list_remove(&destroy.link); }
      Watch(const Watch&) = delete;
      Watch& operator=(const Watch&) = delete;

      ShortcutsInhibitors* owner = nullptr;
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
      // Preserve the user's manual deactivation while a rule temporarily prevents client inhibition.
      bool requestedActive = true;
      wl_listener destroy{};
    };

    static void onNew(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    bool allowedFor(wlr_surface* surface) const;

    SessionContext m_session;
    std::vector<std::unique_ptr<Watch>> m_watches;
    ManualShortcutsInhibit m_manual;
    wl_listener m_new{};
  };

} // namespace umbriel
