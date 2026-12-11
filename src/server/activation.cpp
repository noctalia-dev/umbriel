#include "server/activation.h"

#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "server/server.h"
#include "server/server_internal.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
    constexpr int kLaunchFeedbackDelayMs = 120;
    constexpr int kLaunchFeedbackTimeoutMs = 5000;

    bool processExited(pid_t pid) { return pid > 0 && kill(pid, 0) == -1 && errno == ESRCH; }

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

    std::optional<std::string> processEnvironmentValue(pid_t pid, std::string_view name) {
      if (pid <= 0 || name.empty()) {
        return std::nullopt;
      }
      constexpr size_t kMaximumEnvironmentSize = 1024 * 1024;
      std::ifstream stream("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      if (!stream) {
        return std::nullopt;
      }
      std::string environment(kMaximumEnvironmentSize, '\0');
      stream.read(environment.data(), static_cast<std::streamsize>(environment.size()));
      const auto size = static_cast<size_t>(stream.gcount());
      if (size == environment.size()) {
        return std::nullopt;
      }
      environment.resize(size);
      const std::string prefix = std::string(name) + "=";
      size_t offset = 0;
      while (offset < environment.size()) {
        const size_t end = environment.find('\0', offset);
        const size_t length = (end == std::string::npos ? environment.size() : end) - offset;
        const std::string_view entry(environment.data() + offset, length);
        if (entry.starts_with(prefix)) {
          return std::string(entry.substr(prefix.size()));
        }
        if (end == std::string::npos) {
          break;
        }
        offset = end + 1;
      }
      return std::nullopt;
    }

  } // namespace

  struct Activation::TokenWatch {
    Server* server = nullptr;
    std::chrono::steady_clock::time_point createdAt;
    bool compositorIssued = false;
    bool inputBacked = false;
    bool pointerBacked = false;
    bool launchClaimed = false;
    bool launchFloating = false;
    pid_t launchPid = 0;
    std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace;
    std::string launchScratchpad;
    std::string tokenName;
    std::string launchOutputName;
    std::string launchWorkspaceId;
    wl_listener destroy{};
  };

  Activation::Activation(Server& server, wl_display* display)
      : m_server(server), m_activation(wlr_xdg_activation_v1_create(display)) {
    m_newToken.notify = onNewToken;
    wl_signal_add(&m_activation->events.new_token, &m_newToken);
    m_requestActivate.notify = onRequestActivate;
    wl_signal_add(&m_activation->events.request_activate, &m_requestActivate);
  }

  Activation::~Activation() {
    if (m_feedbackTimer != nullptr) {
      wl_event_source_remove(m_feedbackTimer);
      m_feedbackTimer = nullptr;
    }
    wl_list_remove(&m_newToken.link);
    wl_list_remove(&m_requestActivate.link);
  }

  bool Activation::hasPendingLaunch() const {
    const auto now = std::chrono::steady_clock::now();
    return std::ranges::any_of(m_pendingFeedback, [now](const TokenWatch* watch) {
      return now - watch->createdAt >= std::chrono::milliseconds(kLaunchFeedbackDelayMs);
    });
  }

  void Activation::scheduleFeedbackTimer() const {
    if (m_feedbackTimer == nullptr) {
      return;
    }
    if (m_pendingFeedback.empty()) {
      wl_event_source_timer_update(m_feedbackTimer, 0);
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    auto nextWakeup = m_pendingFeedback.front()->createdAt + std::chrono::milliseconds(kLaunchFeedbackTimeoutMs);
    for (const TokenWatch* watch : m_pendingFeedback) {
      const auto showAt = watch->createdAt + std::chrono::milliseconds(kLaunchFeedbackDelayMs);
      if (showAt > now && showAt < nextWakeup) {
        nextWakeup = showAt;
      }
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(nextWakeup - now).count();
    wl_event_source_timer_update(m_feedbackTimer, static_cast<int>(std::max<int64_t>(remaining, 1)));
  }

  void Activation::clearPendingFeedback(TokenWatch& watch) {
    if (std::erase(m_pendingFeedback, &watch) == 0) {
      return;
    }
    scheduleFeedbackTimer();
    if (std::chrono::steady_clock::now() - watch.createdAt >= std::chrono::milliseconds(kLaunchFeedbackDelayMs)) {
      notifyCursor();
    }
  }

  void Activation::notifyCursor() const {
    if (m_server.stopping()) {
      return;
    }
    if (Cursor* cursor = m_server.cursor()) {
      cursor->refreshInteractiveCursor();
    }
  }

  int Activation::onFeedbackTimer(void* data) {
    auto* self = static_cast<Activation*>(data);
    const auto now = std::chrono::steady_clock::now();
    const auto cutoff = now - std::chrono::milliseconds(kLaunchFeedbackTimeoutMs);
    std::erase_if(self->m_pendingFeedback, [cutoff](const TokenWatch* watch) {
      return watch->createdAt <= cutoff || processExited(watch->launchPid);
    });
    self->scheduleFeedbackTimer();
    self->notifyCursor();
    return 0;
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
    auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    if (watch != nullptr) {
      owner->clearPendingFeedback(*watch);
    }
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
    watch->launchFloating = launchFloating;
    if (config().input.cursor.feedbackOnLaunch && compositorIssued) {
      m_pendingFeedback.push_back(watch);
      if (m_feedbackTimer == nullptr) {
        m_feedbackTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server.display()), onFeedbackTimer, this);
      }
      scheduleFeedbackTimer();
    }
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

  bool Activation::claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token) {
    auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || watch->launchClaimed || watch->launchWorkspace == nullptr) {
      return false;
    }
    watch->launchClaimed = true;
    clearPendingFeedback(*watch);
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
    if (m_activation == nullptr || view.pid() <= 0) {
      return;
    }
    const std::optional<std::string> tokenName = processEnvironmentValue(view.pid(), kLaunchTokenEnvironment);
    if (!tokenName || tokenName->empty()) {
      return;
    }
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_activation, tokenName->c_str());
    const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || !watch->compositorIssued) {
      return;
    }
    claimLaunchOrigin(view, token);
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
    if (!watch->server->stopping()) {
      watch->server->activation().clearPendingFeedback(*watch);
    }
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
