#pragma once

#include <cstdint>
#include <functional>
#include <utility>

struct wlr_seat;
struct wlr_surface;

namespace umbriel {

  // The one way keyboard focus reaches a surface. Toplevels, layer-shell surfaces, X11 windows and the lock screen all
  // route through here so that input.keyboard.track_layout sees every focus change.
  class SeatFocus {
  public:
    // Bypass delivers the enter through an active keyboard grab instead of letting the grab swallow it.
    enum class Grab : uint8_t { Respect, Bypass };

    struct Hooks {
      std::function<void(wlr_surface*, Grab)> enter;
      std::function<void()> clear;
    };

    SeatFocus() = default;
    SeatFocus(const SeatFocus&) = delete;
    SeatFocus& operator=(const SeatFocus&) = delete;

    // Valid from the time the seat and its keyboards exist until they are torn down.
    void attach(wlr_seat* seat, Hooks hooks) {
      m_seat = seat;
      m_hooks = std::move(hooks);
    }
    void detach() {
      m_seat = nullptr;
      m_hooks = {};
    }

    wlr_seat* seat() const { return m_seat; }
    // The surface holding the keyboard, or null.
    wlr_surface* surface() const;
    void enter(wlr_surface* surface, Grab grab = Grab::Respect) { m_hooks.enter(surface, grab); }
    void clear() { m_hooks.clear(); }

  private:
    wlr_seat* m_seat = nullptr;
    Hooks m_hooks;
  };

} // namespace umbriel
