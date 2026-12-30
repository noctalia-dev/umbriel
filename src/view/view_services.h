#pragma once

#include "core/session_context.h"
#include "focus/desktop.h"
#include "scene/scene_context.h"
#include "view/view_hooks.h"

#include <functional>

struct wl_event_loop;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_security_context_v1_state;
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
  class WorkspaceDisplacement;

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
