#include "view/activation.h"

#include "config/config.h"
#include "core/client_pid.h"
#include "core/log.h"
#include "core/process.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <chrono>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    View* viewForSurface(wlr_surface* surface) {
      if (surface == nullptr) {
        return nullptr;
      }
      if (View* view = View::fromSurface(surface)) {
        return view;
      }
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      return wlr_xdg_toplevel_try_from_wlr_surface(root) != nullptr ? View::fromSurface(root) : nullptr;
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

  } // namespace

  struct Activation::TokenWatch {
    Activation* owner = nullptr;
    std::chrono::steady_clock::time_point createdAt;
    bool compositorIssued = false;
    bool inputBacked = false;
    bool pointerBacked = false;
    bool layerShellLaunch = false;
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

  Activation::Activation(
      wl_display* display, const DesktopOutputs& outputs, SessionContext session, Desktop desktop, FocusManager& focus
  )
      : m_outputs(outputs), m_session(session), m_desktop(desktop), m_focus(focus),
        m_activation(wlr_xdg_activation_v1_create(display)) {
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
    Activation* self = wl_container_of(listener, self, m_requestActivate); // NOLINT(modernize-use-auto)
    self->handleRequestActivate(data);
  }

  void Activation::handleRequestActivate(void* data) {
    auto* event = static_cast<wlr_xdg_activation_v1_request_activate_event*>(data);
    wlr_xdg_activation_token_v1* token = event->token;
    const char* tokenName = token != nullptr ? wlr_xdg_activation_token_v1_get_name(token) : nullptr;
    const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    const bool trusted = watch != nullptr && (watch->compositorIssued || watch->inputBacked);
    const auto age = watch != nullptr
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count()
        : -1;
    View* source = token != nullptr ? viewForSurface(token->surface) : nullptr;
    View* target = viewForSurface(event->surface);
    Workspace* targetWorkspace = target != nullptr ? target->workspace() : nullptr;
    const bool targetKeyboardFocused = m_session.seat.surface() != nullptr
        && wlr_surface_get_root_surface(m_session.seat.surface()) == wlr_surface_get_root_surface(event->surface);
    const bool targetPointerFocused = m_session.seat.seat()->pointer_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(m_session.seat.seat()->pointer_state.focused_surface)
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
        source != nullptr && source->role().appId() != nullptr ? source->role().appId() : "",
        token != nullptr && token->app_id != nullptr ? token->app_id : "", static_cast<const void*>(event->surface),
        surfaceClientPid(event->surface),
        target != nullptr && target->role().appId() != nullptr ? target->role().appId() : "",
        target != nullptr && target->mapped(), target != nullptr && target->onActiveWorkspace(), targetKeyboardFocused,
        targetPointerFocused, targetWorkspace != nullptr ? targetWorkspace->name() : "",
        targetWorkspace != nullptr && targetWorkspace->active(),
        targetWorkspace != nullptr && !targetWorkspace->active(), m_session.state.hidden()
    );
    bool launchStartup = false;
    if (target != nullptr && token != nullptr) {
      const bool assigned = claimLaunchOrigin(*target, token);
      const bool associated = tokenName != nullptr && target->opening().consumeActivation(tokenName);
      launchStartup = assigned || associated;
    }
    if (launchStartup && target != nullptr && !target->mapped()) {
      target->opening().deferActivation(trusted);
      kLog.debug(
          "xdg-activation startup placement target_app_id='{}' mapped={} action=defer",
          target != nullptr && target->role().appId() != nullptr ? target->role().appId() : "",
          target != nullptr && target->mapped()
      );
      return;
    }
    if (m_session.state.hidden()) {
      return;
    }

    wlr_surface* root = wlr_surface_get_root_surface(event->surface);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
    if (toplevel == nullptr) {
      return;
    }

    View* entry = View::fromSurface(root);
    if (entry == nullptr) {
      return;
    }
    const std::optional<bool> rulePolicy = entry->rules().resolved().focusOnActivate;
    const bool focusOnActivate = rulePolicy.value_or(trusted || config().general.focusOnActivate);
    DesktopOutput* preferredOutput = m_outputs.preferred();
    Workspace* preferredWorkspace =
        preferredOutput != nullptr && m_desktop.workspaces.groupOn(preferredOutput) != nullptr
        ? m_desktop.workspaces.groupOn(preferredOutput)->active()
        : nullptr;
    const bool launchAway = launchStartup
        && (m_desktop.scratchpads.contains(entry)
                ? m_desktop.scratchpads.pads().activeOn(preferredOutput) != m_desktop.scratchpads.nameFor(entry)
                : entry->workspace() != preferredWorkspace);
    const bool alreadyFocused = entry->activation().activated();
    kLog.debug(
        "xdg-activation policy target_app_id='{}' trusted={} compositor_issued={} input_backed={} mapped={} "
        "focus_on_activate={} already_focused={} action={}",
        entry->role().appId() != nullptr ? entry->role().appId() : "", trusted,
        watch != nullptr && watch->compositorIssued, watch != nullptr && watch->inputBacked, entry->mapped(),
        focusOnActivate, alreadyFocused,
        alreadyFocused ? "none" : (entry->mapped() ? (focusOnActivate && !launchAway ? "focus" : "urgent") : "defer")
    );
    if (alreadyFocused) {
      entry->activation().acknowledgeAttention();
    } else if (!entry->mapped()) {
      entry->opening().deferActivation(trusted);
    } else if (focusOnActivate && !launchAway) {
      m_focus.focusView(entry, FocusReason::XdgActivation);
    } else {
      entry->activation().setUrgent(true);
    }
  }

  void Activation::onNewToken(wl_listener* listener, void* data) {
    Activation* self = wl_container_of(listener, self, m_newToken); // NOLINT(modernize-use-auto)
    auto* token = static_cast<wlr_xdg_activation_token_v1*>(data);
    self->track(token, false);

    View* source = viewForSurface(token->surface);
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    kLog.debug(
        "xdg-activation token token='{}' serial={} seat={} source_surface={} source_pid={} source_app_id='{}' "
        "app_id_hint='{}' source_mapped={} source_visible={} source_keyboard_focused={} source_pointer_focused={}",
        tokenName != nullptr ? tokenName : "<unknown>", token->serial, static_cast<const void*>(token->seat),
        static_cast<const void*>(token->surface), surfaceClientPid(token->surface),
        source != nullptr && source->role().appId() != nullptr ? source->role().appId() : "",
        token->app_id != nullptr ? token->app_id : "", source != nullptr && source->mapped(),
        source != nullptr && source->onActiveWorkspace(),
        source != nullptr
            && self->m_session.seat.surface() != nullptr
            && wlr_surface_get_root_surface(self->m_session.seat.surface())
                == wlr_surface_get_root_surface(token->surface),
        source != nullptr
            && self->m_session.seat.seat()->pointer_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_session.seat.seat()->pointer_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface)
    );
  }

  void Activation::track(
      wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid, bool launchFloating,
      std::string_view launchScratchpad
  ) {
    auto* watch = new TokenWatch();
    watch->owner = this;
    watch->createdAt = std::chrono::steady_clock::now();
    watch->compositorIssued = compositorIssued;
    watch->launchPid = launchPid;
    watch->launchFloating = launchFloating;
    watch->inputBacked = !compositorIssued && token->seat != nullptr && token->surface != nullptr;
    watch->pointerBacked = watch->inputBacked && token->seat->pointer_state.grab_serial == token->serial;
    if (const char* tokenName = wlr_xdg_activation_token_v1_get_name(token)) {
      watch->tokenName = tokenName;
    }

    Workspace* launchWorkspace = nullptr;
    if (compositorIssued) {
      if (DesktopOutput* output = m_outputs.preferred();
          output != nullptr && m_desktop.workspaces.groupOn(output) != nullptr) {
        launchWorkspace = m_desktop.workspaces.groupOn(output)->active();
        watch->launchScratchpad =
            m_desktop.scratchpads.pads().launchDestination(m_desktop.scratchpads.pads().activeOn(output));
      }
    } else if (watch->inputBacked) {
      if (View* source = viewForSurface(token->surface); source != nullptr) {
        watch->launchScratchpad = m_desktop.scratchpads.pads().launchDestination(m_desktop.scratchpads.nameFor(source));
        launchWorkspace = source->workspace();
        // A scratchpad window's launch returns to the workspace under the pad, as its own windows do.
        if (source->placement().pinned() || launchWorkspace == nullptr || launchWorkspace->scratchpad()) {
          if (DesktopOutput* output = source->currentOutput();
              output != nullptr && m_desktop.workspaces.groupOn(output) != nullptr) {
            launchWorkspace = m_desktop.workspaces.groupOn(output)->active();
          }
        }
      } else if (
          LayerSurface* source = LayerSurface::fromSurface(token->surface);
          source != nullptr && source->output() != nullptr && m_desktop.workspaces.groupOn(source->output()) != nullptr
      ) {
        // Keep the origin even if the launcher destroys its surface before the application maps.
        watch->layerShellLaunch = true;
        launchWorkspace = m_desktop.workspaces.groupOn(source->output())->active();
        watch->launchScratchpad =
            m_desktop.scratchpads.pads().launchDestination(m_desktop.scratchpads.pads().activeOn(source->output()));
      }
    }
    // A pad that starts its own application names itself, whether or not it captures launches.
    if (!launchScratchpad.empty()) {
      watch->launchScratchpad = launchScratchpad;
    }
    if (launchWorkspace != nullptr && launchWorkspace->group() != nullptr) {
      watch->launchWorkspace = launchWorkspace->reserveForLaunch();
      watch->launchWorkspaceId = launchWorkspace->id();
      if (DesktopOutput* output = launchWorkspace->group()->output();
          output != nullptr && output->wlr()->name != nullptr) {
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
    std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace = watch->launchWorkspace;
    Workspace* workspace = launchWorkspace->workspace;
    WorkspaceGroup* sourceGroup = workspace != nullptr ? workspace->group() : nullptr;
    WorkspaceGroup* targetGroup = sourceGroup;
    std::string launchOutputName = watch->launchOutputName;
    std::string launchWorkspaceId = watch->launchWorkspaceId;
    bool pointerDrop = false;
    if (watch->launchScratchpad.empty()
        && watch->pointerBacked
        && sameWaylandClient(token->surface, view.role().surface())) {
      DesktopOutput* output = m_outputs.preferred();
      Workspace* pointerWorkspace = output != nullptr && m_desktop.workspaces.groupOn(output) != nullptr
          ? m_desktop.workspaces.groupOn(output)->active()
          : nullptr;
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
        && view.opening().assign(
            tokenName, std::move(launchWorkspace), timeoutMsec, watch->launchScratchpad, watch->launchFloating
        );
    if (assigned) {
      watch->launchClaimed = true;
      watch->launchWorkspace.reset();
    }
    if (sourceGroup != nullptr && !m_session.state.stopping()) {
      sourceGroup->reconcileDynamic();
    }
    if (targetGroup != nullptr && targetGroup != sourceGroup && !m_session.state.stopping()) {
      targetGroup->reconcileDynamic();
    }
    kLog.debug(
        "launch placement token='{}' output='{}' workspace='{}' scratchpad='{}' floating={} target_app_id='{}' "
        "pointer_drop={} assigned={}",
        tokenName != nullptr ? tokenName : "<unknown>", launchOutputName, launchWorkspaceId, watch->launchScratchpad,
        watch->launchFloating, view.role().appId() != nullptr ? view.role().appId() : "", pointerDrop, assigned
    );
    return assigned;
  }

  void Activation::assignLaunchOriginFromEnvironment(View& view) {
    const pid_t pid = view.role().pid();
    if (m_activation == nullptr || pid <= 0) {
      return;
    }
    const std::string environment = readProcessEnvironment(pid);
    const std::string privateToken = environmentValue(environment, kLaunchTokenEnvironment);
    if (!privateToken.empty()) {
      auto* token = wlr_xdg_activation_v1_find_token(m_activation, privateToken.c_str());
      const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
      if (watch != nullptr && watch->compositorIssued && claimLaunchOrigin(view, token)) {
        return;
      }
    }

    // Claimed at the opening configure, so an explicit activation request can claim the destination earlier.
    view.opening().setInheritedToken(environmentValue(environment, "XDG_ACTIVATION_TOKEN"));
  }

  void Activation::claimInheritedLauncherOrigin(View& view) {
    const std::string tokenName = view.opening().takeInheritedToken();
    if (tokenName.empty() || view.opening().pending()) {
      return;
    }
    auto* token = wlr_xdg_activation_v1_find_token(m_activation, tokenName.c_str());
    const auto* watch = token != nullptr ? static_cast<TokenWatch*>(token->data) : nullptr;
    if (watch != nullptr && watch->layerShellLaunch && !watch->launchScratchpad.empty()) {
      claimLaunchOrigin(view, token);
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
    Activation* self = watch->owner;
    const std::string tokenName = watch->tokenName;
    watch->launchWorkspace.reset();
    wl_list_remove(&watch->destroy.link);
    delete watch;
    if (!tokenName.empty()) {
      for (const auto& entry : self->m_desktop.views.all()) {
        if (entry->opening().cancel(tokenName)) {
          break;
        }
      }
    }
    if (group != nullptr && !self->m_session.state.stopping()) {
      group->reconcileDynamic();
    }
  }

} // namespace umbriel
