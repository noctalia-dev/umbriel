#pragma once

#include "core/session_context.h"
#include "focus/desktop.h"
#include "scene/scene_context.h"

#include <cstdint>
#include <functional>

struct wl_event_loop;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_seat_client;
struct wlr_security_context_v1_state;
struct wlr_xdg_toplevel;
struct wl_client;
struct wlr_content_type_manager_v1;

namespace umbriel {

  class Activation;
  class BackgroundEffectManager;
  class CaptureProtection;
  class CaptureSessions;
  class ClientFrames;
  class FocusManager;
  class HitTest;
  class IdleInhibitors;
  class PointerHold;
  class SurfaceColors;
  class ToplevelIconProtocol;
  class View;
  class WorkspaceDisplacement;
  struct EffectSlot;
  enum class EffectKind : std::uint8_t;

  // What a window reports to the pointer and the drags that carry windows, and what it asks of them.
  struct ViewPointerHooks {
    // The scene under a stationary pointer changed.
    std::function<void()> sceneChanged;
    // The next eligible motion must choose hover focus again, even without crossing a border.
    std::function<void()> hoverInvalidated;
    std::function<void(View&)> warpTo;
    // A client asked to be moved or resized by the button it holds. X11 windows name no seat.
    std::function<void(View&, wlr_seat_client*, uint32_t serial)> moveRequested;
    std::function<void(View&, wlr_seat_client*, uint32_t serial, uint32_t edges)> resizeRequested;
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

  // The Wayland globals a window reads client state from, or publishes itself through.
  struct ViewProtocols {
    wl_event_loop* loop;
    wlr_content_type_manager_v1* contentTypes;
    wlr_foreign_toplevel_manager_v1* foreignToplevels;
    wlr_ext_foreign_toplevel_list_v1* extForeignToplevels;
    std::function<const wlr_security_context_v1_state*(const wl_client*)> securityContext;
  };

  // The session's collaborators every window is built with. A View hands each of its parts the ones that part uses.
  struct ViewServices {
    SceneContext scene;
    SessionContext session;
    Desktop desktop;
    FocusManager& focus;
    const PointerHold& hold;
    const HitTest& hitTest;
    ClientFrames& frames;
    IdleInhibitors& idle;
    CaptureSessions& captures;
    CaptureProtection& captureProtection;
    WorkspaceDisplacement& displacement;
    Activation& activation;
    ToplevelIconProtocol& icons;
    SurfaceColors& colors;
    BackgroundEffectManager& backgroundEffects;
    ViewProtocols protocols;
    ViewPointerHooks pointer;
    ViewSessionHooks hooks;
  };

} // namespace umbriel
