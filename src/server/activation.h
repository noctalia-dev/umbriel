#pragma once

#include <string_view>
#include <sys/types.h>
#include <vector>
#include <wayland-server-core.h>

struct wl_display;
struct wl_event_source;
struct wlr_xdg_activation_token_v1;
struct wlr_xdg_activation_v1;

namespace umbriel {
  class Server;
  class View;

  // Owns xdg-activation: which tokens are trusted, where a launched application's first window is placed, and whether
  // an activation request focuses its window or marks it urgent.
  class Activation {
  public:
    Activation(Server& server, wl_display* display);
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
    // Places a window from the launch token its process inherited through the environment.
    void assignLaunchOriginFromEnvironment(View& view);
    // A launch the IPC client started for itself ends its placement claim.
    void completeIpcLaunch(std::string_view tokenName, pid_t pid);
    bool hasPendingLaunch() const;

  private:
    struct TokenWatch;
    bool claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token);
    void clearPendingFeedback(TokenWatch& watch);
    void scheduleFeedbackTimer() const;
    void notifyCursor() const;
    static int onFeedbackTimer(void* data);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onNewToken(wl_listener* listener, void* data);
    static void onTokenDestroy(wl_listener* listener, void* data);

    Server& m_server;
    wlr_xdg_activation_v1* m_activation = nullptr;
    wl_listener m_requestActivate{};
    wl_listener m_newToken{};
    wl_event_source* m_feedbackTimer = nullptr;
    std::vector<TokenWatch*> m_pendingFeedback;
  };

} // namespace umbriel
