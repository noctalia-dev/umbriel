#pragma once

#include <cstdint>
#include <functional>

struct wlr_seat_client;
struct wlr_xdg_toplevel;

namespace umbriel {

  class View;
  struct EffectSlot;
  enum class EffectKind : std::uint8_t;

  // What a change to a window means for a pointer resting on the scene.
  struct ViewHoverHooks {
    // The scene under a stationary pointer changed.
    std::function<void()> sceneChanged;
    // The next eligible motion must choose hover focus again, even without crossing a border.
    std::function<void()> invalidated;
  };

  // A client asked to be moved or resized by the button it holds. X11 windows name no seat.
  struct ViewGrabHooks {
    std::function<void(View&, wlr_seat_client*, uint32_t serial)> moveRequested;
    std::function<void(View&, wlr_seat_client*, uint32_t serial, uint32_t edges)> resizeRequested;
  };

  // What a window reports to the pointer and the drags that carry windows, and what it asks of them.
  struct ViewPointerHooks {
    ViewHoverHooks hover;
    ViewGrabHooks grab;
    std::function<void(View&)> warpTo;
    // The window unmapped: forget the clicks and presses on it.
    std::function<void(const View&)> windowUnmapped;
    std::function<void()> cancelGrab;
    // Whether a client's data drag carries this toplevel.
    std::function<bool(const wlr_xdg_toplevel*)> dragCarries;
    std::function<void(View&, bool tileOnDrop)> carriedWindowMapped;
    std::function<void(View&)> carriedWindowUnmapped;
  };

  // What a window reports to the session that holds it.
  struct ViewSessionHooks {
    // The shell role is gone and the window with it: deletes the view.
    std::function<void(View&)> roleDestroyed;
    std::function<void()> shortcutsInhibitChanged;
    // Chooses the preset an effect slot runs.
    std::function<void(EffectSlot&, EffectKind, bool active)> resolveEffect;
    // Runtime effect selections went away with a window.
    std::function<void()> effectsReleased;
  };

} // namespace umbriel
