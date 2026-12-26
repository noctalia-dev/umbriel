#include "server/activation.h"

#include "core/log.h"
#include "core/process.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "server/server.h"
#include "server/server_internal.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <chrono>
#include <fstream>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    struct TokenWatch {
      Server* server = nullptr;
      std::chrono::steady_clock::time_point createdAt;
      bool compositorIssued = false;
      bool inputBacked = false;
      bool pointerBacked = false;
      bool layerShellLaunch = false;
      bool launchClaimed = false;
      bool launchFloating = false;
      pid_t launchPid = 0;
      int launchPidFd = -1;
      ~TokenWatch() {
        if (launchPidFd >= 0) {
          close(launchPidFd);
        }
      }
      std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace;
      std::string launchScratchpad;
      std::string tokenName;
      std::string launchOutputName;
      std::string launchWorkspaceId;
      wl_listener destroy{};
    };

    bool processAlive(int pidfd) {
      pollfd descriptor{.fd = pidfd, .events = POLLIN, .revents = 0};
      return pidfd >= 0 && poll(&descriptor, 1, 0) == 0;
    }

    wl_client* nativeClient(View& view) {
      return view.toplevel() != nullptr ? wl_resource_get_client(view.toplevel()->resource) : nullptr;
    }

    int peerPidfd([[maybe_unused]] int socket) {
#ifdef SO_PEERPIDFD
      int fd = -1;
      socklen_t length = sizeof(fd);
      if (getsockopt(socket, SOL_SOCKET, SO_PEERPIDFD, &fd, &length) == 0) {
        return fd;
      }
#endif
      return -1;
    }

    bool livePeer(wl_client* client) {
      // A Wayland socket can outlive its connecting process when inherited or passed to another process.
      const int fd = peerPidfd(wl_client_get_fd(client));
      if (fd < 0) {
        return false;
      }
      const bool alive = processAlive(fd);
      close(fd);
      return alive;
    }

    View* viewForSurface(Server& server, wlr_surface* surface) {
      if (surface == nullptr) {
        return nullptr;
      }
      if (View* view = View::fromSurface(surface)) {
        return view;
      }
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      return server_detail::viewForToplevel(server, wlr_xdg_toplevel_try_from_wlr_surface(root));
    }

    bool sameWaylandClient(const wlr_surface* first, const wlr_surface* second) {
      if (first == nullptr || second == nullptr || first->resource == nullptr || second->resource == nullptr) {
        return false;
      }
      return wl_resource_get_client(first->resource) == wl_resource_get_client(second->resource);
    }

    std::string readProcessEnvironment(pid_t pid) {
      constexpr size_t kMaximumEnvironmentSize = 1024 * 1024;
      std::ifstream stream("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      if (!stream) {
        return {};
      }
      std::string environment(kMaximumEnvironmentSize, '\0');
      stream.read(environment.data(), static_cast<std::streamsize>(environment.size()));
      const auto size = static_cast<size_t>(stream.gcount());
      if (size == environment.size()) {
        return {};
      }
      environment.resize(size);
      return environment;
    }

    std::string environmentValue(std::string_view environment, std::string_view name) {
      size_t offset = 0;
      while (offset < environment.size()) {
        const size_t end = environment.find('\0', offset);
        const size_t length = (end == std::string::npos ? environment.size() : end) - offset;
        const std::string_view entry(environment.data() + offset, length);
        if (entry.size() > name.size() && entry.starts_with(name) && entry[name.size()] == '=') {
          return std::string(entry.substr(name.size() + 1));
        }
        if (end == std::string::npos) {
          break;
        }
        offset = end + 1;
      }
      return {};
    }

    wlr_xdg_activation_token_v1* launcherScratchpadToken(wlr_xdg_activation_v1* activation, const std::string& name) {
      if (name.empty()) {
        return nullptr;
      }
      auto* token = wlr_xdg_activation_v1_find_token(activation, name.c_str());
      const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
      return watch != nullptr && watch->layerShellLaunch && !watch->launchClaimed && !watch->launchScratchpad.empty()
          ? token
          : nullptr;
    }

  } // namespace

  struct Activation::StartupWindow {
    Activation* owner = nullptr;
    wl_client* client = nullptr;
    View* first = nullptr;
    std::chrono::steady_clock::time_point deadline;
    std::shared_ptr<WorkspaceLaunchAnchor> workspace;
    std::string scratchpad;
    std::string token;
    bool floating = false;
    bool fallback = false;
    bool inPadAtUnmap = false;
    uint64_t successorId = 0;
    wl_listener disconnect{};
    wl_event_source* timer = nullptr;

    ~StartupWindow() {
      wl_list_remove(&disconnect.link);
      if (timer != nullptr) {
        wl_event_source_remove(timer);
      }
    }
  };

  Activation::Activation(Server& server, wl_display* display)
      : m_server(server), m_activation(wlr_xdg_activation_v1_create(display)) {
    m_newToken.notify = onNewToken;
    wl_signal_add(&m_activation->events.new_token, &m_newToken);
    m_requestActivate.notify = onRequestActivate;
    wl_signal_add(&m_activation->events.request_activate, &m_requestActivate);
  }

  Activation::~Activation() {
    wl_list_remove(&m_newToken.link);
    wl_list_remove(&m_requestActivate.link);
  }

  wlr_xdg_activation_token_v1* Activation::createLaunchToken() {
    return wlr_xdg_activation_token_v1_create(m_activation);
  }

  void Activation::onRequestActivate(wl_listener* listener, void* data) {
    Activation* owner;
    owner = wl_container_of(listener, owner, m_requestActivate);
    Server* self = &owner->m_server;
    auto* event = static_cast<wlr_xdg_activation_v1_request_activate_event*>(data);
    wlr_xdg_activation_token_v1* token = event->token;
    const char* tokenName = token != nullptr ? wlr_xdg_activation_token_v1_get_name(token) : nullptr;
    const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    const bool trusted = watch != nullptr && (watch->compositorIssued || watch->inputBacked);
    const auto age = watch != nullptr
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count()
        : -1;
    View* source = token != nullptr ? viewForSurface(*self, token->surface) : nullptr;
    View* target = viewForSurface(*self, event->surface);
    Workspace* targetWorkspace = target != nullptr ? target->workspace() : nullptr;
    const bool targetKeyboardFocused = self->seat() != nullptr
        && self->seat()->wlr()->keyboard_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->seat()->wlr()->keyboard_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    const bool targetPointerFocused = self->seat() != nullptr
        && self->seat()->wlr()->pointer_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->seat()->wlr()->pointer_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    kLog.debug(
        "xdg-activation activate token='{}' age_ms={} serial={} seat={} source_surface={} source_pid={} "
        "source_app_id='{}' app_id_hint='{}' target_surface={} target_pid={} target_app_id='{}' mapped={} "
        "visible={} keyboard_focused={} pointer_focused={} workspace='{}' workspace_active={} other_workspace={} "
        "locked={}",
        tokenName != nullptr ? tokenName : "<unknown>", age, token != nullptr ? token->serial : 0,
        static_cast<const void*>(token != nullptr ? token->seat : nullptr),
        static_cast<const void*>(token != nullptr ? token->surface : nullptr),
        surfaceClientPid(token != nullptr ? token->surface : nullptr),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token != nullptr && token->app_id != nullptr ? token->app_id : "", static_cast<const void*>(event->surface),
        surfaceClientPid(event->surface), target != nullptr && target->appId() != nullptr ? target->appId() : "",
        target != nullptr && target->mapped(), target != nullptr && target->onActiveWorkspace(), targetKeyboardFocused,
        targetPointerFocused, targetWorkspace != nullptr ? targetWorkspace->name() : "",
        targetWorkspace != nullptr && targetWorkspace->active(),
        targetWorkspace != nullptr && !targetWorkspace->active(), self->sessionLocked()
    );
    bool launchStartup = false;
    if (target != nullptr && token != nullptr) {
      const bool assigned = owner->claimLaunchOrigin(*target, token);
      const bool associated = tokenName != nullptr && target->consumeLaunchActivation(tokenName);
      launchStartup = assigned || associated;
    }
    if (launchStartup && target != nullptr && !target->mapped()) {
      target->deferActivation(trusted);
      kLog.debug(
          "xdg-activation startup placement target_app_id='{}' mapped={} action=defer",
          target != nullptr && target->appId() != nullptr ? target->appId() : "", target != nullptr && target->mapped()
      );
      return;
    }
    if (self->sessionLocked()) {
      return;
    }

    wlr_surface* root = wlr_surface_get_root_surface(event->surface);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
    if (toplevel == nullptr) {
      return;
    }

    for (const auto& entry : self->registry().all()) {
      if (entry->toplevel() == toplevel) {
        const std::optional<bool> rulePolicy = entry->resolvedRules().focusOnActivate;
        const bool focusOnActivate = rulePolicy.value_or(trusted || config().general.focusOnActivate);
        Output* preferredOutput = self->outputFromWlr(self->preferredOutput());
        Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
            ? preferredOutput->workspaceGroup()->active()
            : nullptr;
        const bool launchAway = launchStartup
            && (self->scratchpadManager() != nullptr && self->scratchpadManager()->contains(entry.get())
                    ? self->scratchpadManager()->activeOn(preferredOutput)
                        != self->scratchpadManager()->nameFor(entry.get())
                    : entry->workspace() != preferredWorkspace);
        const bool alreadyFocused = entry->activated();
        kLog.debug(
            "xdg-activation policy target_app_id='{}' trusted={} compositor_issued={} input_backed={} mapped={} "
            "focus_on_activate={} already_focused={} action={}",
            entry->appId() != nullptr ? entry->appId() : "", trusted, watch != nullptr && watch->compositorIssued,
            watch != nullptr && watch->inputBacked, entry->mapped(), focusOnActivate, alreadyFocused,
            alreadyFocused ? "none"
                           : (entry->mapped() ? (focusOnActivate && !launchAway ? "focus" : "urgent") : "defer")
        );
        if (alreadyFocused) {
          entry->setUrgent(false);
        } else if (!entry->mapped()) {
          entry->deferActivation(trusted);
        } else if (focusOnActivate && !launchAway) {
          self->focusView(entry.get(), FocusReason::XdgActivation);
        } else {
          entry->setUrgent(true);
        }
        return;
      }
    }
  }

  void Activation::onNewToken(wl_listener* listener, void* data) {
    Activation* owner;
    owner = wl_container_of(listener, owner, m_newToken);
    Server* self = &owner->m_server;
    auto* token = static_cast<wlr_xdg_activation_token_v1*>(data);
    owner->track(token, false);

    View* source = viewForSurface(*self, token->surface);
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    kLog.debug(
        "xdg-activation token token='{}' serial={} seat={} source_surface={} source_pid={} source_app_id='{}' "
        "app_id_hint='{}' source_mapped={} source_visible={} source_keyboard_focused={} source_pointer_focused={}",
        tokenName != nullptr ? tokenName : "<unknown>", token->serial, static_cast<const void*>(token->seat),
        static_cast<const void*>(token->surface), surfaceClientPid(token->surface),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token->app_id != nullptr ? token->app_id : "", source != nullptr && source->mapped(),
        source != nullptr && source->onActiveWorkspace(),
        source != nullptr
            && self->seat() != nullptr
            && self->seat()->wlr()->keyboard_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->seat()->wlr()->keyboard_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface),
        source != nullptr
            && self->seat() != nullptr
            && self->seat()->wlr()->pointer_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->seat()->wlr()->pointer_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface)
    );
  }

  void Activation::track(
      wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid, bool launchFloating,
      std::string_view launchScratchpad
  ) {
    auto* watch = new TokenWatch();
    watch->server = &m_server;
    watch->createdAt = std::chrono::steady_clock::now();
    watch->compositorIssued = compositorIssued;
    watch->launchPid = launchPid;
    if (compositorIssued && launchPid > 0) {
      watch->launchPidFd = static_cast<int>(syscall(SYS_pidfd_open, launchPid, 0));
    }
    watch->launchFloating = launchFloating;
    watch->inputBacked = !compositorIssued && token->seat != nullptr && token->surface != nullptr;
    watch->pointerBacked = watch->inputBacked && token->seat->pointer_state.grab_serial == token->serial;
    if (const char* tokenName = wlr_xdg_activation_token_v1_get_name(token)) {
      watch->tokenName = tokenName;
    }

    Workspace* launchWorkspace = nullptr;
    if (compositorIssued) {
      if (Output* output = m_server.outputFromWlr(m_server.preferredOutput());
          output != nullptr && output->workspaceGroup() != nullptr) {
        launchWorkspace = output->workspaceGroup()->active();
        if (const ScratchpadManager* scratchpad = m_server.scratchpadManager()) {
          watch->launchScratchpad = scratchpad->launchDestination(scratchpad->activeOn(output));
        }
      }
    } else if (watch->inputBacked) {
      if (View* source = viewForSurface(m_server, token->surface); source != nullptr) {
        if (const ScratchpadManager* scratchpad = m_server.scratchpadManager()) {
          watch->launchScratchpad = scratchpad->launchDestination(scratchpad->nameFor(source));
        }
        launchWorkspace = source->workspace();
        // A scratchpad window's launch returns to the workspace under the pad, as its own windows do.
        if (source->pinned() || launchWorkspace == nullptr || launchWorkspace->scratchpad()) {
          if (Output* output = source->currentOutput(); output != nullptr && output->workspaceGroup() != nullptr) {
            launchWorkspace = output->workspaceGroup()->active();
          }
        }
      } else if (
          LayerSurface* source = LayerSurface::fromSurface(token->surface);
          source != nullptr && source->output() != nullptr && source->output()->workspaceGroup() != nullptr
      ) {
        // Keep the origin even if the launcher destroys its surface before the application maps.
        watch->layerShellLaunch = true;
        launchWorkspace = source->output()->workspaceGroup()->active();
        if (const ScratchpadManager* scratchpad = m_server.scratchpadManager()) {
          watch->launchScratchpad = scratchpad->launchDestination(scratchpad->activeOn(source->output()));
        }
      }
    }
    // A pad that starts its own application names itself, whether or not it captures launches.
    if (!launchScratchpad.empty()) {
      watch->launchScratchpad = launchScratchpad;
    }
    if (launchWorkspace != nullptr && launchWorkspace->group() != nullptr) {
      watch->launchWorkspace = launchWorkspace->reserveForLaunch();
      watch->launchWorkspaceId = launchWorkspace->id();
      if (Output* output = launchWorkspace->group()->output(); output != nullptr && output->wlr()->name != nullptr) {
        watch->launchOutputName = output->wlr()->name;
      }
    }
    watch->destroy.notify = onTokenDestroy;
    wl_signal_add(&token->events.destroy, &watch->destroy);
    token->data = watch;
  }

  bool Activation::claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token, bool fallback) {
    auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    if (watch == nullptr) {
      return false;
    }
    wl_client* client = nativeClient(view);
    // A fallback scratchpad claim still lets an explicit redemption select one other unmapped toplevel on the same
    // Wayland connection (pinned by tests/harness/checks/scratchpad/launcher_environment.sh).
    if (watch->launchClaimed) {
      const auto entry = m_startupWindows.find(client);
      if (fallback || entry == m_startupWindows.end()) {
        return false;
      }
      const StartupWindow& startup = *entry->second;
      const auto* pads = m_server.scratchpadManager();
      if (!startup.fallback
          || startup.first == &view
          || startup.token != watch->tokenName
          || pads == nullptr
          || !pads->hasScratchpad(startup.scratchpad)
          || !view.assignLaunchOrigin(startup.token, startup.workspace, 0, startup.scratchpad, startup.floating)) {
        return false;
      }
      clearStartupWindow(client);
      return true;
    }
    if (watch->launchWorkspace == nullptr) {
      return false;
    }
    watch->launchClaimed = true;
    if (watch->launchPidFd >= 0) {
      close(std::exchange(watch->launchPidFd, -1));
    }
    std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace = watch->launchWorkspace;
    Workspace* workspace = launchWorkspace->workspace;
    WorkspaceGroup* sourceGroup = workspace != nullptr ? workspace->group() : nullptr;
    WorkspaceGroup* targetGroup = sourceGroup;
    std::string launchOutputName = watch->launchOutputName;
    std::string launchWorkspaceId = watch->launchWorkspaceId;
    bool pointerDrop = false;
    if (watch->launchScratchpad.empty()
        && watch->pointerBacked
        && sameWaylandClient(token->surface, view.rootSurface())) {
      Output* output = m_server.outputFromWlr(m_server.preferredOutput());
      Workspace* pointerWorkspace =
          output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
      if (pointerWorkspace != nullptr
          && pointerWorkspace->group() != nullptr
          && pointerWorkspace->group() != sourceGroup) {
        launchWorkspace = pointerWorkspace->reserveForLaunch();
        workspace = pointerWorkspace;
        targetGroup = pointerWorkspace->group();
        launchWorkspaceId = pointerWorkspace->id();
        launchOutputName = output->wlr()->name != nullptr ? output->wlr()->name : "";
        pointerDrop = true;
      }
    }
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    uint32_t timeoutMsec = 0;
    if (token->activation != nullptr && token->activation->token_timeout_msec > 0) {
      const auto age =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count();
      const uint32_t configured = token->activation->token_timeout_msec;
      timeoutMsec = age >= 0 && static_cast<uint64_t>(age) < configured ? configured - static_cast<uint32_t>(age) : 1;
    }
    const bool assigned = workspace != nullptr
        && tokenName != nullptr
        && view.assignLaunchOrigin(
            tokenName, std::move(launchWorkspace), timeoutMsec, watch->launchScratchpad, watch->launchFloating
        );
    if (assigned && client != nullptr && !watch->launchScratchpad.empty() && !view.openingParented()) {
      using namespace std::chrono;
      const auto deadline = watch->createdAt + seconds(10);
      const auto remaining =
          std::max(ceil<milliseconds>(deadline - steady_clock::now()), milliseconds(fallback ? timeoutMsec : 0));
      if (remaining.count() > 0) {
        auto startup = std::make_unique<StartupWindow>();
        startup->owner = this;
        startup->client = client;
        startup->first = &view;
        startup->deadline = deadline;
        startup->workspace = watch->launchWorkspace;
        startup->scratchpad = watch->launchScratchpad;
        startup->token = watch->tokenName;
        startup->floating = watch->launchFloating;
        startup->fallback = fallback;
        startup->disconnect.notify = [](wl_listener* listener, void*) {
          StartupWindow* entry;
          entry = wl_container_of(listener, entry, disconnect);
          entry->owner->clearStartupWindow(entry->client);
        };
        wl_client_add_destroy_listener(client, &startup->disconnect);
        startup->timer = wl_event_loop_add_timer(
            wl_display_get_event_loop(m_server.display()),
            [](void* data) {
              auto* entry = static_cast<StartupWindow*>(data);
              entry->owner->clearStartupWindow(entry->client);
              return 0;
            },
            startup.get()
        );
        if (startup->timer != nullptr
            && wl_event_source_timer_update(startup->timer, static_cast<int>(remaining.count())) == 0) {
          clearStartupWindow(client);
          m_startupWindows.emplace(client, std::move(startup));
        }
      }
    }
    watch->launchWorkspace.reset();
    if (sourceGroup != nullptr && !m_server.stopping()) {
      sourceGroup->reconcileDynamic();
    }
    if (targetGroup != nullptr && targetGroup != sourceGroup && !m_server.stopping()) {
      targetGroup->reconcileDynamic();
    }
    kLog.debug(
        "launch placement token='{}' output='{}' workspace='{}' scratchpad='{}' floating={} target_app_id='{}' "
        "pointer_drop={} assigned={}",
        tokenName != nullptr ? tokenName : "<unknown>", launchOutputName, launchWorkspaceId, watch->launchScratchpad,
        watch->launchFloating, view.appId() != nullptr ? view.appId() : "", pointerDrop, assigned
    );
    return assigned;
  }

  void Activation::assignLaunchOriginFromEnvironment(View& view) {
    if (const auto entry = m_startupWindows.find(nativeClient(view)); entry != m_startupWindows.end()) {
      view.m_startupSuccessorId = entry->second->successorId;
    }
    const pid_t pid = view.pid();
    if (m_activation == nullptr || pid <= 0) {
      return;
    }
    const std::string environment = readProcessEnvironment(pid);
    const std::string privateToken = environmentValue(environment, kLaunchTokenEnvironment);
    if (!privateToken.empty()) {
      auto* token = wlr_xdg_activation_v1_find_token(m_activation, privateToken.c_str());
      const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
      if (watch != nullptr && watch->compositorIssued && claimLaunchOrigin(view, token, true)) {
        return;
      }
    }

    // Defer inherited XDG_ACTIVATION_TOKEN claims until first map so an explicit activation request can claim the
    // destination earlier (pinned by tests/harness/checks/scratchpad/launcher_environment.sh).
    std::string tokenName = environmentValue(environment, "XDG_ACTIVATION_TOKEN");
    if (launcherScratchpadToken(m_activation, tokenName) != nullptr) {
      view.m_inheritedActivationToken = std::move(tokenName);
    }
  }

  void Activation::claimInheritedLauncherOrigin(View& view) {
    const std::string tokenName = std::exchange(view.m_inheritedActivationToken, {});
    if (view.m_launchPlacementPending || view.m_hasEverMapped) {
      return;
    }
    // Match a live compositor-spawned process to its native Wayland peer at first map when the environment path has
    // no claim (pinned by tests/harness/checks/scratchpad/launcher_environment.sh).
    if (wl_client* client = nativeClient(view); client != nullptr) {
      pid_t pid = 0;
      wl_client_get_credentials(client, &pid, nullptr, nullptr);
      wlr_xdg_activation_token_v1* token;
      wl_list_for_each(token, &m_activation->tokens, link) {
        const auto* watch = static_cast<TokenWatch*>(token->data);
        if (watch != nullptr
            && !watch->launchClaimed
            && watch->launchPid == pid
            && processAlive(watch->launchPidFd)
            && livePeer(client)
            && claimLaunchOrigin(view, token, true)) {
          return;
        }
      }
    }
    if (auto* token = launcherScratchpadToken(m_activation, tokenName);
        token != nullptr && claimLaunchOrigin(view, token, true)) {
      return;
    }

    // If the initial scratchpad toplevel was destroyed while still in the pad, hand off to one independent successor
    // on the same connection within 2s of destruction and 10s of launch
    // (pinned by tests/harness/checks/scratchpad/launcher_environment.sh).
    wl_client* client = nativeClient(view);
    const auto entry = m_startupWindows.find(client);
    if (entry == m_startupWindows.end()
        || view.m_startupSuccessorId == 0
        || view.m_startupSuccessorId != entry->second->successorId
        || view.openingParented()) {
      return;
    }
    const StartupWindow& startup = *entry->second;
    const auto* pads = m_server.scratchpadManager();
    if (std::chrono::steady_clock::now() >= startup.deadline) {
      return;
    }
    if (pads != nullptr
        && pads->hasScratchpad(startup.scratchpad)
        && view.assignLaunchOrigin(startup.token, startup.workspace, 0, startup.scratchpad, startup.floating)) {
      view.consumeLaunchActivation(startup.token);
    }
    clearStartupWindow(client);
  }

  void Activation::clearStartupWindow(wl_client* client) {
    const auto entry = m_startupWindows.find(client);
    if (entry == m_startupWindows.end()) {
      return;
    }
    Workspace* workspace = entry->second->workspace->workspace;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    m_startupWindows.erase(entry);
    if (group != nullptr && !m_server.stopping()) {
      group->reconcileDynamic();
    }
  }

  void Activation::forgetScratchpad(std::string_view name) {
    for (auto entry = m_startupWindows.begin(); entry != m_startupWindows.end();) {
      const auto& [client, startup] = *entry++;
      if (startup->scratchpad == name) {
        clearStartupWindow(client);
      }
    }
  }

  void Activation::noteLaunchViewMap(View& view, bool admitted) {
    if (!admitted) {
      wl_client* client = nativeClient(view);
      const auto entry = m_startupWindows.find(client);
      if (entry != m_startupWindows.end() && entry->second->first == &view) {
        clearStartupWindow(client);
      }
    }
  }

  void Activation::noteLaunchViewUnmap(View& view) {
    const auto entry = m_startupWindows.find(nativeClient(view));
    const auto* pads = m_server.scratchpadManager();
    if (entry != m_startupWindows.end() && entry->second->first == &view) {
      entry->second->inPadAtUnmap = pads != nullptr && pads->nameFor(&view) == entry->second->scratchpad;
    }
  }

  void Activation::noteLaunchViewDestroy(View& view) {
    using namespace std::chrono;
    wl_client* client = nativeClient(view);
    const auto entry = m_startupWindows.find(client);
    if (entry == m_startupWindows.end() || entry->second->first != &view) {
      return;
    }
    StartupWindow& startup = *entry->second;
    const auto* pads = m_server.scratchpadManager();
    const auto now = steady_clock::now();
    startup.deadline = std::min(startup.deadline, now + seconds(2));
    const auto remaining = ceil<milliseconds>(startup.deadline - now);
    if (!startup.inPadAtUnmap
        || pads == nullptr
        || !pads->hasScratchpad(startup.scratchpad)
        || startup.workspace->workspace == nullptr) {
      clearStartupWindow(client);
      return;
    }
    // Explicit redemption of a fallback claim follows the token lifetime. Only implicit replacement has a
    // short deadline after destruction.
    const bool liveFallback =
        startup.fallback && wlr_xdg_activation_v1_find_token(m_activation, startup.token.c_str()) != nullptr;
    if (!liveFallback
        && (remaining.count() <= 0
            || wl_event_source_timer_update(startup.timer, static_cast<int>(remaining.count())) != 0)) {
      clearStartupWindow(client);
      return;
    }
    startup.first = nullptr;
    if (remaining.count() > 0) {
      startup.successorId = ++m_nextSuccessorId;
    }
  }

  void Activation::completeIpcLaunch(std::string_view tokenName, pid_t pid) {
    if (m_activation == nullptr || tokenName.empty() || pid <= 0) {
      return;
    }
    const std::string name(tokenName);
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_activation, name.c_str());
    const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    // A CLI helper inside a launch script must leave the script's application placement intact.
    if (watch != nullptr && watch->compositorIssued && !watch->launchClaimed && watch->launchPid == pid) {
      wlr_xdg_activation_token_v1_destroy(token);
    }
  }

  void Activation::onTokenDestroy(wl_listener* listener, void* /*data*/) {
    TokenWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Workspace* workspace = watch->launchWorkspace != nullptr ? watch->launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    Server* server = watch->server;
    const std::string tokenName = watch->tokenName;
    watch->launchWorkspace.reset();
    wl_list_remove(&watch->destroy.link);
    delete watch;
    if (server != nullptr && !tokenName.empty()) {
      for (const auto& entry : server->registry().all()) {
        if (entry->cancelLaunchOrigin(tokenName)) {
          break;
        }
      }
    }
    if (group != nullptr && server != nullptr && !server->stopping()) {
      group->reconcileDynamic();
    }
  }

} // namespace umbriel
