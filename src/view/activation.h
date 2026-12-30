#pragma once

#include "core/session_context.h"
#include "focus/desktop.h"

#include <string_view>
#include <sys/types.h>
#include <wayland-server-core.h>

struct wl_display;
struct wlr_xdg_activation_token_v1;
struct wlr_xdg_activation_v1;

namespace umbriel {
  class DesktopOutputs;
  class FocusManager;
  class View;

  // Owns xdg-activation: which tokens are trusted, where a launched application's first window is placed, and whether
  // an activation request focuses its window or marks it urgent.
  class Activation {
  public:
    Activation(
        wl_display* display, const DesktopOutputs& outputs, SessionContext session, Desktop desktop, FocusManager& focus
    );
    ~Activation();

    Activation(const Activation&) = delete;
    Activation& operator=(const Activation&) = delete;

    // A token for a compositor-started launch, or null when none could be created. `track` it once the launched
    // process has a pid.
    wlr_xdg_activation_token_v1* createLaunchToken();
    void track(
        wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid = 0, bool launchFloating = false,
        std::string_view launchScratchpad = {}
    );
    // Claims a private launch token and remembers a standard token carried by the process.
    void assignLaunchOriginFromEnvironment(View& view);
    // Claims the remembered launcher token for its scratchpad unless an explicit activation request placed the view.
    void claimInheritedLauncherOrigin(View& view);
    // A launch the IPC client started for itself ends its placement claim.
    void completeIpcLaunch(std::string_view tokenName, pid_t pid);

  private:
    struct TokenWatch;

    bool claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token);
    void handleRequestActivate(void* data);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onNewToken(wl_listener* listener, void* data);
    static void onTokenDestroy(wl_listener* listener, void* data);

    const DesktopOutputs& m_outputs;
    SessionContext m_session;
    Desktop m_desktop;
    FocusManager& m_focus;
    wlr_xdg_activation_v1* m_activation = nullptr;
    wl_listener m_requestActivate{};
    wl_listener m_newToken{};
  };

} // namespace umbriel
