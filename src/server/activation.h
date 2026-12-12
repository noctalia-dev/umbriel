#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unordered_map>
#include <wayland-server-core.h>

struct wl_display;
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
    // Claims a private launch token and remembers a standard token carried by the process.
    void assignLaunchOriginFromEnvironment(View& view);
    // Gives explicit pre-map activation requests priority over inherited scratchpad placement.
    void claimInheritedLauncherOrigin(View& view);
    void noteLaunchViewMap(View& view, bool admitted);
    void noteLaunchViewUnmap(View& view);
    void noteLaunchViewDestroy(View& view);
    void forgetScratchpad(std::string_view name);
    // A launch the IPC client started for itself ends its placement claim.
    void completeIpcLaunch(std::string_view tokenName, pid_t pid);

  private:
    struct StartupWindow;
    void clearStartupWindow(wl_client* client);
    bool claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token, bool fallback = false);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onNewToken(wl_listener* listener, void* data);
    static void onTokenDestroy(wl_listener* listener, void* data);

    Server& m_server;
    wlr_xdg_activation_v1* m_activation = nullptr;
    std::unordered_map<wl_client*, std::unique_ptr<StartupWindow>> m_startupWindows;
    uint64_t m_nextSuccessorId = 0;
    wl_listener m_requestActivate{};
    wl_listener m_newToken{};
  };

} // namespace umbriel
