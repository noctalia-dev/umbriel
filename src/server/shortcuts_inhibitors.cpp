#include "server/shortcuts_inhibitors.h"

#include "core/log.h"
#include "input/seat.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  }

  ShortcutsInhibitors::ShortcutsInhibitors(Server& server) : m_server(server) {}

  ShortcutsInhibitors::~ShortcutsInhibitors() = default;

  bool ShortcutsInhibitors::connect(wl_display* display) {
    wlr_keyboard_shortcuts_inhibit_manager_v1* manager = wlr_keyboard_shortcuts_inhibit_v1_create(display);
    if (manager == nullptr) {
      return false;
    }
    m_new.notify = onNew;
    wl_signal_add(&manager->events.new_inhibitor, &m_new);
    return true;
  }

  void ShortcutsInhibitors::disconnect() { wl_list_remove(&m_new.link); }

  void ShortcutsInhibitors::clearManual() { m_manual.clear(); }

  bool ShortcutsInhibitors::active() const {
    wlr_seat* seat = m_server.seat()->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (!m_server.sessionState().hidden() && m_manual.enabled(focused)) {
      return true;
    }
    return focused != nullptr
        && allowedFor(focused)
        && std::ranges::any_of(m_watches, [seat, focused](const auto& watch) {
             const wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
             return inhibitor->active && inhibitor->seat == seat && inhibitor->surface == focused;
           });
  }

  bool ShortcutsInhibitors::allowedFor(wlr_surface* surface) const {
    View* view = surface != nullptr ? View::fromSurface(wlr_surface_get_root_surface(surface)) : nullptr;
    return view == nullptr || view->allowsShortcutsInhibit();
  }

  void ShortcutsInhibitors::refresh() {
    for (const auto& watch : m_watches) {
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
      const bool active = watch->requestedActive && allowedFor(inhibitor->surface);
      if (active && !inhibitor->active) {
        wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
      } else if (!active && inhibitor->active) {
        wlr_keyboard_shortcuts_inhibitor_v1_deactivate(inhibitor);
      }
    }
  }

  bool ShortcutsInhibitors::toggle() {
    if (m_server.sessionState().hidden()) {
      return false;
    }
    wlr_seat* seat = m_server.seat()->wlr();
    wlr_surface* focused = seat->keyboard_state.focused_surface;
    if (focused == nullptr) {
      return false;
    }

    const bool enable = !active();
    // A client may have created an inhibitor after manual passthrough began.
    // Disable both sources together so a single escape always restores binds.
    m_manual.disable(focused);
    bool clientInhibitor = false;
    for (const auto& watch : m_watches) {
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = watch->inhibitor;
      if (inhibitor->seat != seat || inhibitor->surface != focused) {
        continue;
      }
      watch->requestedActive = enable;
      clientInhibitor = allowedFor(focused);
    }
    refresh();
    if (enable && !clientInhibitor) {
      m_manual.enable(focused);
    }
    return true;
  }

  void ShortcutsInhibitors::onNew(wl_listener* listener, void* data) {
    ShortcutsInhibitors* self;
    self = wl_container_of(listener, self, m_new);
    auto* inhibitor = static_cast<wlr_keyboard_shortcuts_inhibitor_v1*>(data);
    auto watch = std::make_unique<Watch>();
    watch->owner = self;
    watch->inhibitor = inhibitor;
    watch->destroy.notify = onDestroy;
    wl_signal_add(&inhibitor->events.destroy, &watch->destroy);
    self->m_watches.push_back(std::move(watch));
    self->refresh();
    kLog.debug("keyboard shortcuts inhibitor {}", inhibitor->active ? "activated" : "blocked by window rule");
  }

  void ShortcutsInhibitors::onDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, destroy);
    ShortcutsInhibitors* owner = watch->owner;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(owner->m_watches, [watch](const std::unique_ptr<Watch>& candidate) {
      return candidate.get() == watch;
    });
    kLog.debug("keyboard shortcuts inhibitor removed");
  }

} // namespace umbriel
