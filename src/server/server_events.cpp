#include "config/change.h"
#include "config/config.h"
#include "config/config_watcher.h"
#include "config/store.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/background_effect.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    View* viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel) {
      if (toplevel == nullptr) {
        return nullptr;
      }
      for (const auto& entry : server.registry().all()) {
        if (entry->toplevel() == toplevel) {
          return entry.get();
        }
      }
      return nullptr;
    }

    View* viewForSurface(Server& server, wlr_surface* surface) {
      if (surface == nullptr) {
        return nullptr;
      }
      if (View* view = View::fromSurface(surface)) {
        return view;
      }
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      return viewForToplevel(server, wlr_xdg_toplevel_try_from_wlr_surface(root));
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

    wlr_xdg_toplevel_decoration_v1_mode resolvedDecorationMode(wlr_xdg_toplevel_decoration_v1* decoration) {
      // Only clients whose connection prefers SSD can see the manager. Honor
      // an explicit request, otherwise keep the server-side preference.
      wlr_xdg_toplevel_decoration_v1_mode mode = decoration->requested_mode;
      if (mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_NONE) {
        mode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
      }
      return mode;
    }

    struct XdgDecorationWatch {
      wlr_xdg_toplevel_decoration_v1* decoration = nullptr;
      wlr_xdg_toplevel_decoration_v1_mode pendingMode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
      wl_listener requestMode{};
      wl_listener surfaceCommit{};
      wl_listener destroy{};
    };

    void clearDecorationCommit(XdgDecorationWatch* watch) {
      if (watch->surfaceCommit.notify == nullptr) {
        return;
      }
      wl_list_remove(&watch->surfaceCommit.link);
      watch->surfaceCommit.notify = nullptr;
    }

    void onDecorationSurfaceCommit(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, surfaceCommit);
      if (watch->decoration == nullptr
          || watch->decoration->toplevel == nullptr
          || !watch->decoration->toplevel->base->initial_commit) {
        return;
      }
      wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
      clearDecorationCommit(watch);
    }

    void applyXdgDecorationMode(XdgDecorationWatch* watch) {
      if (watch == nullptr || watch->decoration == nullptr || watch->decoration->toplevel == nullptr) {
        return;
      }
      wlr_xdg_surface* surface = watch->decoration->toplevel->base;
      if (surface == nullptr) {
        return;
      }
      watch->pendingMode = resolvedDecorationMode(watch->decoration);
      if (View* view = View::fromSurface(surface->surface)) {
        view->setXdgDecorationPreference(watch->pendingMode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
      }
      // set_mode schedules a configure; that asserts unless the xdg_surface is ready.
      if (surface->initialized) {
        clearDecorationCommit(watch);
        wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
        return;
      }
      if (watch->surfaceCommit.notify != nullptr) {
        return;
      }
      watch->surfaceCommit.notify = onDecorationSurfaceCommit;
      wl_signal_add(&surface->surface->events.commit, &watch->surfaceCommit);
    }

    void onDecorationRequestMode(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, requestMode);
      applyXdgDecorationMode(watch);
    }

    void onDecorationDestroy(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (watch->decoration != nullptr) {
        if (watch->decoration->toplevel != nullptr && watch->decoration->toplevel->base != nullptr) {
          if (View* view = View::fromSurface(watch->decoration->toplevel->base->surface)) {
            view->setXdgDecorationPreference(std::nullopt);
          }
        }
        watch->decoration->data = nullptr;
      }
      wl_list_remove(&watch->requestMode.link);
      clearDecorationCommit(watch);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

    struct LegacyDecorationWatch {
      wlr_server_decoration* decoration = nullptr;
      wl_listener mode{};
      wl_listener destroy{};
    };

    void applyLegacyDecorationMode(wlr_server_decoration* decoration) {
      if (View* view = View::fromSurface(decoration->surface)) {
        view->setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
      }
    }

    void onLegacyDecorationMode(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, mode);
      applyLegacyDecorationMode(watch->decoration);
    }

    void onLegacyDecorationDestroy(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (View* view = View::fromSurface(watch->decoration->surface)) {
        view->setLegacyDecorationPreference(std::nullopt);
      }
      wl_list_remove(&watch->mode.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace
  void Server::applyConfig(const ConfigEffects& effects) {
    if (!effects.any()) {
      return;
    }
    // Settle every interaction whose meaning depends on the workspace axis or the
    // layout objects about to be replaced, while those still exist.
    if (effects.workspaceLayout || effects.workspaceInventory || effects.outputState) {
      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }
    }
    if (effects.effects) {
      reconcileEffectSelections();
    }
    if (effects.animation || effects.effects) {
      effectRegistry().prepare(m_renderer);
    }
    if (effects.effects) {
      // The next frame re-arms the effect timer from the new max_fps.
      for (const auto& output : m_outputs) {
        if (output->effectEligible() > 0) {
          output->scheduleEffectFrame();
        }
      }
    }

    if (effects.sceneBlur) {
      const Config::Appearance::Blur& blur = config().appearance.blur;
      wlr_scene_set_blur_data(
          m_scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
          static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
      );
      m_backgroundEffect->setBlurAvailable(blur.enabled && blur.clientRequests);
      for (const auto& output : m_outputs) {
        output->markDirty(Dirty::LayerArrange);
      }
    }
    if (effects.input) {
      applyKeyboardConfig();
      for (const auto& pointer : m_pointers) {
        applyPointerConfig(pointer->device);
      }
      for (const auto& tablet : m_tabletDevices) {
        applyTabletConfig(*tablet);
      }
      for (const auto& touch : m_touchDevices) {
        applyTouchConfig(*touch);
      }
      for (const auto& pad : m_tabletPads) {
        applyTabletPadConfig(*pad);
      }
      m_seat->applyConfig();
      m_cursor->applyConfig();
      for (const auto& output : m_outputs) {
        output->applyCursorConfig();
      }
    }
    if (effects.internalUi) {
      markDirty(Dirty::Cheatsheet);
    }
    if (effects.outputState) {
      // A successful output-policy reload is the explicit boundary for
      // temporary output-management choices, including overrides retained for
      // a currently disconnected monitor.
      m_outputEnableOverrides.clear();
      m_deferOutputManagerConfig = true;
      for (const auto& output : m_outputs) {
        (void)output->applyOutputState();
      }
      m_deferOutputManagerConfig = false;
      for (const auto& output : m_outputs) {
        if (output->desktopEnabled()) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != output.get() && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(output.get(), fallback);
      }
      scheduleDisplacedViewRestore();
      updateOutputManagerConfig();
      // A disabled output must not keep keyboard focus: pull it onto a live one.
      refocus();
      // Scale may have changed; every surface must hear about it or scale-aware
      // clients keep mapping input with the stale scale.
      refreshSurfaceScales();
    }
    if (effects.tearingPolicy) {
      for (const auto& output : m_outputs) {
        output->resetTearingState();
      }
    }
    if (effects.directScanoutPolicy) {
      for (const auto& output : m_outputs) {
        output->applyDirectScanoutConfig();
      }
    }
    if (effects.workspaceInventory) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->reconcileInventory();
        }
      }
    }
    if (effects.workspaceLayout) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->refreshLayouts();
        }
      }
      m_cursor->cancelStaleTiledResize();
    }
    if (effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->refreshConfigChrome();
      }
      // An open menu never commits again, so a blur change would otherwise wait for its next frame.
      Popup::refreshAllBlur();
      // Screen and cursor presets take their palette from [colors] too.
      m_effects.applyOutputEffects();
      markDirty(Dirty::Backdrop);
      if (m_sessionLocked) {
        updateLockBlank();
      }
    }
    if (effects.effects && !effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->applyDynamicRules();
      }
    }
    if (effects.animation && m_scratchpadManager != nullptr) {
      m_scratchpadManager->applyConfig();
    }
    // Scratchpad workspaces are in no output's inventory, so the refreshLayouts pass above does not reach them.
    if ((effects.workspaceLayout || effects.viewChrome) && m_scratchpadManager != nullptr) {
      m_scratchpadManager->refreshLayouts();
    }
    if (effects.layerEffects) {
      for (const auto& layer : m_layerSurfaces) {
        if (layer->mapped()) {
          layer->applyConfig();
        }
      }
    }
    if (effects.dialogAttachment) {
      // Focus moves promote views in the registry, so walk a snapshot.
      std::vector<View*> views;
      views.reserve(m_registry.all().size());
      for (const auto& view : m_registry.all()) {
        views.push_back(view.get());
      }
      for (View* view : views) {
        if (view->mapped()) {
          view->reconcileAttachment();
        }
      }
    }
  }

  void Server::applyKeyboardConfig() {
    xkb_keymap_unref(m_compiledKeymap);
    m_compiledKeymap = nullptr;
    m_surfaceLayouts.clear();
    for (const auto& keyboard : m_keyboards) {
      keyboard->applyConfig();
      if (m_inputCapture != nullptr && !keyboard->virtualDevice()) {
        m_inputCapture->updateKeymap(keyboard->wlr());
      }
      // A rebuilt keymap can gain locks absent from its predecessor. Reapply
      // shared state after the per-device restoration has finished.
      refreshKeyboardLeds();
    }
    if (m_eisInput != nullptr) {
      m_eisInput->applyConfig();
    }
    if (m_keyboardLayoutSource != nullptr) {
      syncKeyboardLayout(m_keyboardLayoutSource);
      notifyKeyboardLayoutIpc();
    }
  }

  xkb_keymap* Server::compileKeymap(const XkbNames& names) {
    if (m_compiledKeymap == nullptr || names != m_compiledKeymapNames) {
      xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
      if (context == nullptr) {
        return nullptr;
      }
      const xkb_rule_names rules{
          .rules = nullptr,
          .model = names.model.empty() ? nullptr : names.model.c_str(),
          .layout = names.layout.empty() ? nullptr : names.layout.c_str(),
          .variant = names.variant.empty() ? nullptr : names.variant.c_str(),
          .options = names.options.empty() ? nullptr : names.options.c_str(),
      };
      xkb_keymap* keymap = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
      xkb_context_unref(context);
      if (keymap == nullptr) {
        return nullptr;
      }
      xkb_keymap_unref(m_compiledKeymap);
      m_compiledKeymap = keymap;
      m_compiledKeymapNames = names;
    }
    return xkb_keymap_ref(m_compiledKeymap);
  }

  bool Server::refreshSystemKeymap() {
    XkbNames names = usesSystemXkbNames(config().input) ? querySystemKeymap() : XkbNames{};
    if (names == m_systemKeymap) {
      return false;
    }
    if (!names.empty()) {
      kLog.info(
          "using the systemd-localed keymap: layout='{}' variant='{}' options='{}' model='{}'", names.layout,
          names.variant, names.options, names.model
      );
    }
    m_systemKeymap = std::move(names);
    return true;
  }

  void Server::handleConfigReload(const ConfigReloadResult& result) {
    if (result.success) {
      if (m_globalShortcuts != nullptr) {
        m_globalShortcuts->refreshConfig();
      }
      const bool systemKeymapChanged = refreshSystemKeymap();
      if (result.change.drm) {
        kLog.warn("DRM configuration changed; restart Umbriel to apply it");
      }
      if (result.change.keybinds) {
        m_bindCooldowns.clear();
        m_pendingReleases.reconcileReleaseBinds(config().keybinds);
      }
      if (result.change.scratchpads && m_scratchpadManager != nullptr) {
        m_scratchpadManager->reconcileConfig();
      }
      if (result.effects.invalidatesOverview()) {
        // A four-finger gesture must not reopen a presentation this close invalidates.
        m_gestures->cancelForLayoutChange();
        m_overview->forceClose();
      }
      applyConfig(result.effects);
      if (result.change.general) {
        fx_renderer_set_nvidia_sync_workaround(m_renderer, config().general.nvidiaSyncWorkaround);
        if (m_xwayland != nullptr) {
          m_xwayland->updatePrimaryOutput();
        }
      }
      if (systemKeymapChanged && !result.effects.input) {
        applyKeyboardConfig();
      }
      if ((result.change.colors || result.change.appearance) && m_ipc != nullptr) {
        m_ipc->notifyThemeChanged();
      }
      const std::string changed = result.change.summary();
      const std::string effects = result.effects.summary();
      kLog.info(
          "config reloaded (sections: {}; effects: {})", changed.empty() ? "none" : changed,
          effects.empty() ? "none" : effects
      );
    }
    showConfigDiagnostics();
    markDirty(Dirty::Cheatsheet);
    if (m_configWatcher != nullptr) {
      m_configWatcher->watch(configWatchPaths());
    }
  }

  // Sends frame callbacks to toplevels off the rendered scene that could not be suspended (see
  // kBackgroundFrameIntervalMs).
  int Server::onBackgroundFrameTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);

    for (const auto& view : self->m_registry.all()) {
      // A presented view gets its callbacks from the outputs that draw it, including the outgoing workspace mid-slide,
      // and a background_render view from its own faster tick. A suspended one gets them only to commit a configure it
      // still owes, such as a resize while hidden.
      if (!view->mapped()
          || view->presented()
          || view->backgroundRender()
          || (view->suspended() && !view->configureOutstanding())) {
        continue;
      }
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }

    if (self->m_backgroundFrameTimer != nullptr) {
      wl_event_source_timer_update(self->m_backgroundFrameTimer, kBackgroundFrameIntervalMs);
    }
    return 0;
  }

  namespace {
    // A hidden background_render window's callback interval: its output's refresh period, or 60 Hz when the output
    // reports none (headless and nested outputs).
    int backgroundRenderIntervalMs(const View& view) {
      const Output* output = view.currentOutput();
      const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
      if (refreshMhz <= 0) {
        return 16;
      }
      return std::max(1, (1'000'000 + refreshMhz / 2) / refreshMhz);
    }

    bool needsBackgroundRender(const View& view) {
      return view.mapped() && view.backgroundRender() && !view.presented();
    }
  } // namespace

  int Server::onBackgroundRenderTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    for (const auto& view : self->m_registry.all()) {
      if (!needsBackgroundRender(*view)) {
        continue;
      }
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }
    self->armBackgroundRenderTimer();
    return 0;
  }

  void Server::armBackgroundRenderTimer() {
    if (m_backgroundRenderTimer == nullptr) {
      return;
    }
    int interval = 0;
    for (const auto& view : m_registry.all()) {
      if (needsBackgroundRender(*view)) {
        const int candidate = backgroundRenderIntervalMs(*view);
        interval = interval == 0 ? candidate : std::min(interval, candidate);
      }
    }
    // Zero disarms the timer.
    wl_event_source_timer_update(m_backgroundRenderTimer, interval);
  }

  void Server::scheduleSuspensionSync() {
    if (m_stopping || m_suspensionSyncIdle != nullptr) {
      return;
    }
    m_suspensionSyncIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onSuspensionSyncIdle, this);
    if (m_suspensionSyncIdle == nullptr) {
      kLog.error("failed to register suspension sync idle source");
    }
  }

  void Server::onSuspensionSyncIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_suspensionSyncIdle = nullptr;
    for (const auto& view : server->m_registry.all()) {
      view->syncSuspendedState();
    }
    server->armBackgroundRenderTimer();
  }

  bool Server::viewRenderedOffscreen(const View& view) const {
    if (view.backgroundRender() || (m_overview != nullptr && m_overview->presentsLive(&view))) {
      return true;
    }
    return viewCaptured(view);
  }

  bool Server::viewCaptured(const View& view) const {
    return std::ranges::any_of(m_imageCopySessions, [&view](const std::unique_ptr<ImageCopySessionWatch>& watch) {
      return watch->session != nullptr && std::ranges::any_of(view.m_captureSources, [&watch](const auto& capture) {
               return capture->source == watch->session->source;
             });
    });
  }

  int Server::onStartupRulesTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    for (const auto& view : self->m_registry.all()) {
      view->refreshStartupRuleEffects();
    }
    for (const auto& layer : self->m_layerSurfaces) {
      layer->refreshStartupRuleEffects();
    }
    return 0;
  }

  // Fires when the underlying GL context is invalidated (GPU reset, VRAM lost after suspend, driver-detected hang); the
  // renderer must be rebuilt, since GL calls into a dead context do nothing. Defer rebuilding until this signal and the
  // failed render call have both unwound.
  void Server::onRendererLost(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_rendererLost);
    if (self->m_stopping || self->m_rendererRecoveryIdle != nullptr) {
      return;
    }
    self->m_rendererRecoveryIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(self->m_display), onRendererRecoveryIdle, self);
    if (self->m_rendererRecoveryIdle == nullptr) {
      kLog.error("could not defer renderer recovery, terminating");
      self->stop();
    }
  }

  void Server::onRendererRecoveryIdle(void* data) {
    auto* self = static_cast<Server*>(data);
    self->m_rendererRecoveryIdle = nullptr;
    if (!self->m_stopping) {
      self->recreateRenderer();
    }
  }

  void Server::recreateRenderer() {
    kLog.warn("GPU context lost, recreating renderer");

    wlr_renderer* oldRenderer = m_renderer;
    wlr_allocator* oldAllocator = m_allocator;

    wlr_renderer* newRenderer = m_backendManager->createRenderer();
    if (newRenderer == nullptr) {
      kLog.error("could not recreate fx_renderer after GPU reset, terminating");
      stop();
      return;
    }
    wlr_allocator* newAllocator = createAllocator(m_backend, newRenderer);
    if (newAllocator == nullptr) {
      kLog.error("could not recreate allocator after GPU reset, terminating");
      wlr_renderer_destroy(newRenderer);
      stop();
      return;
    }
    if (!m_backendManager->verifyOpenDevices("after renderer recovery")) {
      wlr_allocator_destroy(newAllocator);
      wlr_renderer_destroy(newRenderer);
      kLog.error("renderer recovery opened an excluded GPU, terminating");
      stop();
      return;
    }

    // Rewire the lost signal onto the new renderer BEFORE swapping the pointers so that
    // a second reset during recreation is delivered.
    wl_list_remove(&m_rendererLost.link);
    wl_signal_add(&newRenderer->events.lost, &m_rendererLost);

    for (const auto& output : m_outputs) {
      if (auto* group = output->workspaceGroup()) {
        group->cancelReveal();
      }
    }
    m_renderer = newRenderer;
    m_allocator = newAllocator;
    effectRegistry().prepare(m_renderer);
    // Rebind existing caches before the old renderer invalidates its programs.
    // A frozen clock may deduplicate every subsequent animation tick.
    for (const auto& view : m_registry.all()) {
      if (view->mapped()) {
        view->syncAnimationEffects();
      }
    }
    if (m_overview != nullptr) {
      m_overview->refreshEffectBindings();
    }

    // Point the compositor at the new renderer so clients' shm/dma-buf textures get
    // re-imported on next attach.
    wlr_compositor_set_renderer(m_compositor, newRenderer);

    // Re-init every output's render pipeline with the new renderer/allocator, and force
    // a fresh frame so damage tracking rebuilds from scratch.
    for (const auto& output : m_outputs) {
      wlr_output* wlrOutput = output->wlr();
      wlr_output_init_render(wlrOutput, newAllocator, newRenderer);
      wlr_output_schedule_frame(wlrOutput);
    }

    wlr_allocator_destroy(oldAllocator);
    wlr_renderer_destroy(oldRenderer);

    kLog.info("renderer recreated");
  }

  void
  Server::onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST
        || message == nullptr
        || message->resource == nullptr
        || message->message == nullptr
        || message->arguments_count != 1
        || message->arguments == nullptr) {
      return;
    }
    const char* resourceClass = wl_resource_get_class(message->resource);
    if (resourceClass == nullptr
        || std::string_view(resourceClass) != "xdg_toplevel"
        || std::string_view(message->message->name) != "set_parent") {
      return;
    }

    auto* server = static_cast<Server*>(data);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_from_resource(message->resource);
    if (View* view = viewForToplevel(*server, toplevel)) {
      // wlroots has not handled the request yet, so the raw nullable object is
      // still available even when its toplevel has not mapped.
      view->recordOpeningParentRequest(message->arguments[0].o != nullptr);
    }
  }

  void Server::onNewOutput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newOutput);
    self->addOutput(static_cast<wlr_output*>(data));
  }

  void Server::onNewInput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newInput);
    auto* device = static_cast<wlr_input_device*>(data);
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
      self->addKeyboard(device);
      break;
    case WLR_INPUT_DEVICE_POINTER:
      self->addPointer(device);
      break;
    case WLR_INPUT_DEVICE_TOUCH:
      self->addTouch(device);
      break;
    case WLR_INPUT_DEVICE_TABLET:
      self->addTablet(device);
      break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
      self->addTabletPad(device);
      break;
    case WLR_INPUT_DEVICE_SWITCH:
      self->addSwitch(device);
      break;
    default:
      break;
    }
    self->updateSeatCapabilities();
  }

  void Server::onNewXdgToplevel(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgToplevel);
    View& view = self->adoptView(std::make_unique<View>(*self, static_cast<wlr_xdg_toplevel*>(data)));
    wlr_server_decoration* decoration = nullptr;
    wl_list_for_each(decoration, &self->m_serverDecorationManager->decorations, link) {
      if (decoration->surface == view.rootSurface()) {
        view.setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
        break;
      }
    }
  }

  View& Server::adoptView(std::unique_ptr<View> view) {
    View& adopted = m_registry.add(std::move(view));
    assignLaunchOriginFromEnvironment(adopted);
    return adopted;
  }

  void Server::onSetXdgToplevelTag(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelTag);
    const auto* event = static_cast<wlr_xdg_toplevel_tag_manager_v1_set_tag_event*>(data);
    if (View* view = viewForToplevel(*self, event->toplevel)) {
      view->setXdgTag(event->tag != nullptr ? event->tag : "");
    }
  }

  void Server::onNewXdgDialog(wl_listener* /*listener*/, void* data) {
    auto* dialog = static_cast<wlr_xdg_dialog_v1*>(data);
    if (View* view = View::fromSurface(dialog->xdg_toplevel->base->surface)) {
      view->setDialog(dialog);
    }
  }

  void Server::onNewXdgPopup(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgPopup);
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // Layer-shell popups (and any popup without a parent yet) are handled
    // elsewhere; parent can be null when xdg_shell emits new_popup.
    if (popup->parent == nullptr || wlr_xdg_surface_try_from_wlr_surface(popup->parent) == nullptr) {
      return;
    }
    View* owner = View::fromSurface(popup->parent);
    new Popup(popup, nullptr, owner != nullptr ? owner->captureTree() : nullptr, self);
  }

  void Server::onNewXdgDecoration(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgDecoration);
    auto* decoration = static_cast<wlr_xdg_toplevel_decoration_v1*>(data);
    auto* watch = new XdgDecorationWatch{.decoration = decoration};
    decoration->data = watch;
    watch->requestMode.notify = onDecorationRequestMode;
    wl_signal_add(&decoration->events.request_mode, &watch->requestMode);
    watch->destroy.notify = onDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyXdgDecorationMode(watch);
    (void)self;
  }

  void Server::onNewLegacyDecoration(wl_listener*, void* data) {
    auto* decoration = static_cast<wlr_server_decoration*>(data);
    auto* watch = new LegacyDecorationWatch{.decoration = decoration};
    watch->mode.notify = onLegacyDecorationMode;
    wl_signal_add(&decoration->events.mode, &watch->mode);
    watch->destroy.notify = onLegacyDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyLegacyDecorationMode(decoration);
  }

  void Server::onNewLayerSurface(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newLayerSurface);
    auto surface = std::make_unique<LayerSurface>(*self, static_cast<wlr_layer_surface_v1*>(data));
    if (surface->layerSurface() == nullptr) {
      return;
    }
    self->m_layerSurfaces.push_back(std::move(surface));
    self->scheduleIpcLayersEvent();
  }

  void Server::onNewSessionLock(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newSessionLock);
    self->beginSessionLock(static_cast<wlr_session_lock_v1*>(data));
  }

  void Server::onNewPointerConstraint(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newPointerConstraint);
    self->m_cursor->handleNewConstraint(static_cast<wlr_pointer_constraint_v1*>(data));
  }

  void Server::onNewVirtualKeyboard(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualKeyboard);
    auto* keyboard = static_cast<wlr_virtual_keyboard_v1*>(data);
    if (keyboard->keyboard.keymap != nullptr) {
      self->addKeyboard(&keyboard->keyboard.base);
      self->updateSeatCapabilities();
      return;
    }

    // Virtual-keyboard creation and keymap upload are separate protocol
    // requests. Do not expose the device until it has a usable map, otherwise
    // wlroots broadcasts a transient no-keymap event to every keyboard client.
    auto* pending = new PendingVirtualKeyboard{
        .server = self,
        .keyboard = &keyboard->keyboard,
    };
    pending->keymap.notify = onPendingVirtualKeyboardKeymap;
    wl_signal_add(&keyboard->keyboard.events.keymap, &pending->keymap);
    pending->destroy.notify = onPendingVirtualKeyboardDestroy;
    wl_signal_add(&keyboard->keyboard.base.events.destroy, &pending->destroy);
  }

  void Server::onPendingVirtualKeyboardKeymap(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, keymap);
    if (pending->keyboard->keymap == nullptr) {
      return;
    }

    Server* server = pending->server;
    wlr_input_device* device = &pending->keyboard->base;
    destroyPendingVirtualKeyboard(pending);
    server->addKeyboard(device);
    server->updateSeatCapabilities();
  }

  void Server::onPendingVirtualKeyboardDestroy(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, destroy);
    destroyPendingVirtualKeyboard(pending);
  }

  void Server::destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending) {
    wl_list_remove(&pending->keymap.link);
    wl_list_remove(&pending->destroy.link);
    delete pending;
  }

  void Server::onNewVirtualPointer(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualPointer);
    auto* event = static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(data);
    auto* vpointer = event->new_pointer;

    auto device = std::make_unique<VirtualPointerDevice>();
    device->server = self;
    device->vpointer = vpointer;
    device->destroy.notify = onVirtualPointerDestroy;
    wl_resource_add_destroy_listener(vpointer->resource, &device->destroy);

    // Attach to the cursor exactly like a physical pointer (see addPointer), so a virtual pointer runs the same Cursor
    // pipeline: hover, click-to-focus, mouse binds, and interactive move and resize.
    self->m_cursor->attachInputDevice(&vpointer->pointer.base);
    if (event->suggested_output != nullptr) {
      wlr_cursor_map_input_to_output(self->m_cursor->wlr(), &vpointer->pointer.base, event->suggested_output);
    }

    self->m_virtualPointers.push_back(std::move(device));
  }

  void Server::onVirtualPointerDestroy(wl_listener* listener, void* /*data*/) {
    VirtualPointerDevice* device;
    device = wl_container_of(listener, device, destroy);
    // wlr_cursor detaches the device itself when the pointer is destroyed.
    device->server->m_pendingReleases.forgetSource(&device->vpointer->pointer.base);
    wl_list_remove(&device->destroy.link);
    std::erase_if(device->server->m_virtualPointers, [device](const std::unique_ptr<VirtualPointerDevice>& ptr) {
      return ptr.get() == device;
    });
  }

  void Server::onNewIdleInhibitor(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newIdleInhibitor);
    auto* inhibitor = static_cast<wlr_idle_inhibitor_v1*>(data);
    auto* watch = new IdleInhibitorWatch();
    watch->server = self;
    watch->destroy.notify = onIdleInhibitorDestroy;
    wl_signal_add(&inhibitor->events.destroy, &watch->destroy);
    self->updateIdleInhibit();
  }

  void Server::onIdleInhibitorDestroy(wl_listener* listener, void* /*data*/) {
    IdleInhibitorWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    delete watch;
    server->updateIdleInhibit();
  }

  void Server::onNewImageCopySession(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newImageCopySession);
    auto* session = static_cast<wlr_ext_image_copy_capture_session_v1*>(data);
    auto watch = std::make_unique<ImageCopySessionWatch>();
    watch->server = self;
    watch->session = session;
    watch->output = wlr_output_try_from_ext_image_capture_source_v1(session->source);
    watch->destroy.notify = onImageCopySessionDestroy;
    wl_signal_add(&session->events.destroy, &watch->destroy);
    self->m_imageCopySessions.push_back(std::move(watch));
    self->scheduleSuspensionSync();
    self->refreshCaptureRuleEffects(session->source);
    self->refreshScreenCastEffect(self->m_imageCopySessions.back()->output);
  }

  // The session's render lock is released after this signal; the frame it schedules runs from an idle, without it.
  void Server::onImageCopySessionDestroy(wl_listener* listener, void* /*data*/) {
    ImageCopySessionWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wlr_ext_image_capture_source_v1* source = watch->session->source;
    wlr_output* captured = watch->output;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_imageCopySessions, [watch](const std::unique_ptr<ImageCopySessionWatch>& entry) {
      return entry.get() == watch;
    });
    for (const auto& output : server->m_outputs) {
      output->scheduleEffectCaptureRelease();
    }
    server->scheduleSuspensionSync();
    server->refreshCaptureRuleEffects(source);
    server->refreshScreenCastEffect(captured);
  }

  // `effects.screen_cast` follows the sessions on an output source; only that output rebinds.
  void Server::refreshScreenCastEffect(wlr_output* output) {
    Output* target = outputFromWlr(output);
    if (target == nullptr) {
      return;
    }
    const std::string before(target->screenEffectSlot().effectiveName());
    resolveOutputEffect(*target);
    if (target->screenEffectSlot().effectiveName() != before) {
      kLog.debug("{} screen effect '{}' -> '{}'", output->name, before, target->screenEffectSlot().effectiveName());
      target->applyOutputEffects();
    }
  }

  // `match.is_cast_target` follows the sessions on a window's source. Output sources match no view and change nothing.
  // Closing a cast window ends its session from inside ~View, while the registry holds the dying entry as null.
  void Server::refreshCaptureRuleEffects(const wlr_ext_image_capture_source_v1* source) {
    for (const auto& view : m_registry.all()) {
      if (view != nullptr && std::ranges::any_of(view->m_captureSources, [source](const auto& capture) {
            return capture->source == source;
          })) {
        view->refreshStateRuleEffects();
      }
    }
  }

  void Server::onNewShortcutsInhibitor(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newShortcutsInhibitor);
    auto* inhibitor = static_cast<wlr_keyboard_shortcuts_inhibitor_v1*>(data);
    auto watch = std::make_unique<ShortcutsInhibitorWatch>();
    watch->server = self;
    watch->inhibitor = inhibitor;
    watch->destroy.notify = onShortcutsInhibitorDestroy;
    wl_signal_add(&inhibitor->events.destroy, &watch->destroy);
    self->m_shortcutsInhibitors.push_back(std::move(watch));
    self->refreshKeyboardShortcutsInhibitors();
    kLog.debug("keyboard shortcuts inhibitor {}", inhibitor->active ? "activated" : "blocked by window rule");
  }

  void Server::onShortcutsInhibitorDestroy(wl_listener* listener, void* /*data*/) {
    ShortcutsInhibitorWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_shortcutsInhibitors, [watch](const std::unique_ptr<ShortcutsInhibitorWatch>& candidate) {
      return candidate.get() == watch;
    });
    kLog.debug("keyboard shortcuts inhibitor removed");
  }
  void Server::onPointerDestroy(wl_listener* listener, void* /*data*/) {
    PointerDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    server->m_pendingReleases.forgetSource(watch->device);
    if (server->m_inputCapture != nullptr) {
      server->m_inputCapture->forgetAbsoluteDevice(watch->device);
      if ((server->m_inputCapture->capabilities() & 2U) != 0) {
        server->m_inputCapture->suspend();
      }
    }
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_pointers, [watch](const std::unique_ptr<PointerDevice>& pointer) {
      return pointer.get() == watch;
    });
  }

  void Server::onRequestActivate(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_requestActivate);
    auto* event = static_cast<wlr_xdg_activation_v1_request_activate_event*>(data);
    wlr_xdg_activation_token_v1* token = event->token;
    const char* tokenName = token != nullptr ? wlr_xdg_activation_token_v1_get_name(token) : nullptr;
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    const bool trusted = watch != nullptr && (watch->compositorIssued || watch->inputBacked);
    const auto age = watch != nullptr
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count()
        : -1;
    View* source = token != nullptr ? viewForSurface(*self, token->surface) : nullptr;
    View* target = viewForSurface(*self, event->surface);
    Workspace* targetWorkspace = target != nullptr ? target->workspace() : nullptr;
    const bool targetKeyboardFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    const bool targetPointerFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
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
        targetWorkspace != nullptr && !targetWorkspace->active(), self->m_sessionLocked
    );
    bool launchStartup = false;
    if (target != nullptr && token != nullptr) {
      const bool assigned = self->claimLaunchOrigin(*target, token);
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
    if (self->m_sessionLocked) {
      return;
    }

    wlr_surface* root = wlr_surface_get_root_surface(event->surface);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
    if (toplevel == nullptr) {
      return;
    }

    for (const auto& entry : self->m_registry.all()) {
      if (entry->toplevel() == toplevel) {
        const std::optional<bool> rulePolicy = entry->resolvedRules().focusOnActivate;
        const bool focusOnActivate = rulePolicy.value_or(trusted || config().general.focusOnActivate);
        Output* preferredOutput = self->outputFromWlr(self->preferredOutput());
        Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
            ? preferredOutput->workspaceGroup()->active()
            : nullptr;
        const bool launchAway = launchStartup
            && (self->m_scratchpadManager != nullptr && self->m_scratchpadManager->contains(entry.get())
                    ? self->m_scratchpadManager->activeOn(preferredOutput)
                        != self->m_scratchpadManager->nameFor(entry.get())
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

  void Server::onNewActivationToken(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newActivationToken);
    auto* token = static_cast<wlr_xdg_activation_token_v1*>(data);
    self->trackActivationToken(token, false);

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
            && self->m_seat != nullptr
            && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface),
        source != nullptr
            && self->m_seat != nullptr
            && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface)
    );
  }

  void Server::trackActivationToken(
      wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid, bool launchFloating
  ) {
    auto* watch = new ActivationTokenWatch();
    watch->server = this;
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
      if (Output* output = outputFromWlr(preferredOutput()); output != nullptr && output->workspaceGroup() != nullptr) {
        launchWorkspace = output->workspaceGroup()->active();
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(output);
        }
      }
    } else if (watch->inputBacked) {
      if (View* source = viewForSurface(*this, token->surface); source != nullptr) {
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->nameFor(source);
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
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(source->output());
        }
      }
    }
    if (launchWorkspace != nullptr && launchWorkspace->group() != nullptr) {
      watch->launchWorkspace = launchWorkspace->reserveForLaunch();
      watch->launchWorkspaceId = launchWorkspace->id();
      if (Output* output = launchWorkspace->group()->output(); output != nullptr && output->wlr()->name != nullptr) {
        watch->launchOutputName = output->wlr()->name;
      }
    }
    watch->destroy.notify = onActivationTokenDestroy;
    wl_signal_add(&token->events.destroy, &watch->destroy);
    token->data = watch;
  }

  bool Server::claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token) {
    auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || watch->launchClaimed || watch->launchWorkspace == nullptr) {
      return false;
    }
    watch->launchClaimed = true;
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
      Output* output = outputFromWlr(preferredOutput());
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
    if (sourceGroup != nullptr && !m_stopping) {
      sourceGroup->reconcileDynamic();
    }
    if (targetGroup != nullptr && targetGroup != sourceGroup && !m_stopping) {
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

  void Server::assignLaunchOriginFromEnvironment(View& view) {
    if (m_xdgActivation == nullptr || view.pid() <= 0) {
      return;
    }
    const std::optional<std::string> tokenName = processEnvironmentValue(view.pid(), kLaunchTokenEnvironment);
    if (!tokenName || tokenName->empty()) {
      return;
    }
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, tokenName->c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || !watch->compositorIssued) {
      return;
    }
    claimLaunchOrigin(view, token);
  }

  void Server::completeIpcLaunch(std::string_view tokenName, pid_t pid) {
    if (m_xdgActivation == nullptr || tokenName.empty() || pid <= 0) {
      return;
    }
    const std::string name(tokenName);
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, name.c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    // A CLI helper inside a launch script must leave the script's application placement intact.
    if (watch != nullptr && watch->compositorIssued && !watch->launchClaimed && watch->launchPid == pid) {
      wlr_xdg_activation_token_v1_destroy(token);
    }
  }

  void Server::onActivationTokenDestroy(wl_listener* listener, void* /*data*/) {
    ActivationTokenWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Workspace* workspace = watch->launchWorkspace != nullptr ? watch->launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    Server* server = watch->server;
    const std::string tokenName = watch->tokenName;
    watch->launchWorkspace.reset();
    wl_list_remove(&watch->destroy.link);
    delete watch;
    if (server != nullptr && !tokenName.empty()) {
      for (const auto& entry : server->m_registry.all()) {
        if (entry->cancelLaunchOrigin(tokenName)) {
          break;
        }
      }
    }
    if (group != nullptr && server != nullptr && !server->m_stopping) {
      group->reconcileDynamic();
    }
  }

  void Server::onWorkspaceCommit(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_workspaceCommit);
    self->handleWorkspaceCommit(data);
  }

  void Server::onSetGamma(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setGamma);
    auto* event = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(data);
    if (Output* out = self->outputFromWlr(event->output)) {
      out->onGammaChanged(event->control);
    }
  }

  void Server::handleWorkspaceCommit(void* data) {
    auto* event = static_cast<wlr_ext_workspace_v1_commit_event*>(data);
    wlr_ext_workspace_v1_request* request = nullptr;
    wl_list_for_each(request, event->requests, link) {
      switch (request->type) {
      case WLR_EXT_WORKSPACE_V1_REQUEST_CREATE_WORKSPACE: {
        WorkspaceGroup* group = workspaceGroupFromHandle(request->create_workspace.group);
        if (group != nullptr) {
          group->createWorkspace(request->create_workspace.name);
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE: {
        if (Workspace* workspace = workspaceFromHandle(request->activate.workspace)) {
          workspace->group()->activate(workspace);
          refocus(workspace->group()->output());
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE: {
        if (Workspace* workspace = workspaceFromHandle(request->deactivate.workspace)) {
          workspace->group()->deactivate(workspace);
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_ASSIGN:
        // Workspaces stay bound to their output group.
        break;
      case WLR_EXT_WORKSPACE_V1_REQUEST_REMOVE:
        break;
      }
    }
  }

  Workspace* Server::workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const {
    if (handle == nullptr || handle->data == nullptr) {
      return nullptr;
    }
    auto* workspace = static_cast<Workspace*>(handle->data);
    return workspace->group()->workspaceFromHandle(handle);
  }

  WorkspaceGroup* Server::workspaceGroupFromHandle(wlr_ext_workspace_group_handle_v1* handle) const {
    if (handle == nullptr || handle->data == nullptr) {
      return nullptr;
    }
    return static_cast<WorkspaceGroup*>(handle->data);
  }

  void Server::updateIdleInhibit() {
    bool inhibited = false;
    wlr_idle_inhibitor_v1* inhibitor;
    wl_list_for_each(inhibitor, &m_idleInhibitManager->inhibitors, link) {
      wlr_surface* root = wlr_surface_get_root_surface(inhibitor->surface);
      if (root == nullptr) {
        continue;
      }

      if (m_sessionLocked) {
        wlr_session_lock_surface_v1* lockSurface = wlr_session_lock_surface_v1_try_from_wlr_surface(root);
        inhibited =
            lockSurface != nullptr && root->mapped && lockSurface->output != nullptr && lockSurface->output->enabled;
      } else if (View* view = View::fromSurface(root)) {
        int x = 0;
        int y = 0;
        inhibited = view->mapped() && wlr_scene_node_coords(&view->sceneTree()->node, &x, &y);
      } else if (wlr_layer_surface_v1* wlrLayer = wlr_layer_surface_v1_try_from_wlr_surface(root)) {
        auto* layer = static_cast<LayerSurface*>(wlrLayer->data);
        Output* output = layer != nullptr ? layer->output() : nullptr;
        int x = 0;
        int y = 0;
        inhibited = layer != nullptr
            && layer->mapped()
            && output != nullptr
            && output->wlr()->enabled
            && wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
      }

      if (inhibited) {
        break;
      }
    }
    if (inhibited != m_idleInhibited) {
      m_idleInhibited = inhibited;
      kLog.debug("idle {}", inhibited ? "inhibited" : "no longer inhibited");
    }
    wlr_idle_notifier_v1_set_inhibited(m_idleNotifier, inhibited);
  }

  void Server::notifyIdleActivity() { wlr_idle_notifier_v1_notify_activity(m_idleNotifier, m_seat->wlr()); }

  void Server::notifyInputActivity() {
    wakeDpmsOutputs();
    notifyIdleActivity();
  }

  void Server::wakeDpmsOutputs() {
    const bool anyPowered = std::ranges::any_of(m_outputs, [](const std::unique_ptr<Output>& output) {
      return output->desktopEnabled() && !output->dpmsOff();
    });
    if (anyPowered) {
      return;
    }
    for (const auto& output : m_outputs) {
      if (output->dpmsOff()) {
        (void)output->setPowered(true);
      }
    }
  }

  void Server::beginSessionLock(wlr_session_lock_v1* lock) {
    m_permissions->failGlobalShortcuts();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts->suspend();
    }
    if (m_inputCapture != nullptr) {
      m_inputCapture->suspend();
    }
    if (m_permissions->captureApprovalPending()) {
      m_permissions->dismissConfirmation();
    }
    if (m_sessionLock != nullptr) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    m_sessionLock = std::make_unique<SessionLock>(*this, lock);
    updateDrmLeaseState();
    m_sessionLock->start();
  }

  void Server::activateSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }

    if (!m_sessionLocked) {
      m_lockFocusOutput.clear();
      if (View* focused = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
        if (Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
          if (const Output* output = workspace->group()->output(); output != nullptr) {
            m_lockFocusOutput = output->wlr()->name;
          }
        }
      }

      m_permissions->dismissConfirmation();
      if (m_inputCapture != nullptr) {
        m_inputCapture->suspend();
      }
      if (m_globalShortcuts != nullptr) {
        m_globalShortcuts->suspend();
      }
      if (m_eisInput != nullptr) {
        m_eisInput->setSessionLocked(true);
      }
      m_sessionLocked = true;
      m_effects.setSuspended(true);
      m_effects.applyOutputEffects();
      m_overview->forceClose();
      m_overlays->hideForLock();
      m_cursor->resetMode();
      m_cursor->clearConstraint();
      clearNormalFocus();
      updateIdleInhibit();
    }

    updateLockBlank();
    setLockBlankEnabled(true);
    m_sceneRoots->raiseLock();
  }

  void Server::unlockSession() {
    m_sessionLocked = false;
    if (m_eisInput != nullptr) {
      m_eisInput->setSessionLocked(false);
    }
    m_effects.setSuspended(false);
    m_effects.applyOutputEffects();
    for (const auto& output : m_outputs) {
      if (output->effectEligible() > 0) {
        output->scheduleEffectFrame();
      }
    }
    updateIdleInhibit();
    setLockBlankEnabled(false);
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    Output* output = m_lockFocusOutput.empty() ? nullptr : outputFromName(m_lockFocusOutput);
    m_lockFocusOutput.clear();
    refocus(output);
  }

  void Server::removeSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }
    m_sessionLock.reset();
    updateDrmLeaseState();
    if (!m_sessionLocked) {
      m_sceneRoots->setEnabled(SceneRoot::Lock, false);
    }
  }

  void Server::setLockBlankEnabled(bool enabled) {
    m_sceneRoots->setEnabled(SceneRoot::Lock, enabled);
    wlr_scene_node_set_enabled(&m_lockBlank->node, enabled);
    if (enabled) {
      m_sceneRoots->raiseLock();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void Server::updateLockBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_lockBlank, color.data());
    wlr_scene_rect_set_size(m_lockBlank, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_lockBlank->node, layoutBox.x, layoutBox.y);
  }

  void Server::updateBackdrop() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_color(m_backdrop, config().colors.backdrop.data());
    wlr_scene_rect_set_size(m_backdrop, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_backdrop->node, layoutBox.x, layoutBox.y);
    for (const auto& output : m_outputs) {
      output->markBlurBackgroundDirty();
    }
  }

  void Server::addOutput(wlr_output* output) {
    if (output->non_desktop) {
      if (m_drmLeaseManager == nullptr || !m_drmLeaseManager->offerOutput(output)) {
        kLog.warn("non-desktop output {} is unavailable for DRM leasing", output->name);
      }
      return;
    }
    if (!m_pendingOutputName.empty()) {
      // Before the Output exists: adding it to the layout advertises the name to clients, and it cannot change after.
      wlr_output_set_name(output, m_pendingOutputName.c_str());
    }
    m_outputs.push_back(std::make_unique<Output>(*this, output));
    scheduleDisplacedViewRestore();
    markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_sessionLocked) {
      updateLockBlank();
      m_sceneRoots->raiseLock();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    refreshSurfaceScales();
  }

  void Server::notifyOverviewChanged() {
    if (m_ipc != nullptr) {
      m_ipc->notifyOverviewChanged();
    }
  }

  void Server::notifySubmapChanged() {
    if (m_ipc != nullptr) {
      m_ipc->notifySubmapChanged();
    }
  }

  void Server::scheduleIpcWindowsEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyWindowsChanged();
    }
  }

  void Server::scheduleIpcWorkspacesEvent() {
    // Outputs report their active workspace and focus, which move with the workspace list.
    scheduleIpcOutputsEvent();
    if (m_ipc != nullptr) {
      m_ipc->notifyWorkspacesChanged();
    }
  }

  void Server::scheduleIpcLayersEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyLayersChanged();
    }
  }

  void Server::scheduleIpcOutputsEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyOutputsChanged();
    }
  }

  void Server::onLayerKeyboardFocusChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_layerKeyboardFocusChange);
    self->scheduleIpcLayersEvent();
  }

  void Server::removeView(View* view) {
    if (view == nullptr) {
      return;
    }
    for (const auto& output : m_outputs) {
      output->forgetHdrView(view);
    }
    const bool hadKeyboardFocus = m_seat->wlr()->keyboard_state.focused_surface == view->rootSurface();
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->remove(view);
    }
    View* replacement = nullptr;
    Output* output = nullptr;
    if (Workspace* workspace = view->workspace()) {
      if (workspace->group() != nullptr) {
        output = workspace->group()->output();
      }
      replacement = workspace->removeView(view);
      view->detachWorkspace();
    }
    const bool restoreAfterRemoval = view->displacedHome().has_value();
    m_cursor->forgetView(view);
    m_focus.forgetView(view);
    m_registry.remove(view);
    if (restoreAfterRemoval) {
      scheduleDisplacedViewRestore();
    }
    if (hadKeyboardFocus) {
      notifyKeyboardClearFocus();
      // A scratchpad's replacement can be a window its single-window mode is not showing.
      if (replacement != nullptr && replacement->onActiveWorkspace()) {
        focusView(replacement);
      } else {
        refocus(output);
      }
    }
  }

  void Server::removeLayerSurface(LayerSurface* layerSurface, wlr_output* output) {
    std::erase_if(m_layerSurfaces, [layerSurface](const std::unique_ptr<LayerSurface>& entry) {
      return entry.get() == layerSurface;
    });
    arrangeLayers(output);
    scheduleIpcLayersEvent();
  }

  void Server::onToplevelCaptureRequest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_toplevelCaptureRequest);
    auto* request = static_cast<wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request*>(data);

    if (request->toplevel_handle == nullptr || request->toplevel_handle->data == nullptr) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }
    auto* view = static_cast<View*>(request->toplevel_handle->data);

    if (view->captureBlocked()) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }

    View::CaptureScaleClient& scaleClient = view->captureScaleClient(request->client);
    const bool privateSource = scaleClient.controller;
    wl_client* sourceClient = privateSource ? request->client : nullptr;
    auto existing = std::ranges::find_if(view->m_captureSources, [sourceClient](const auto& capture) {
      return capture->client == sourceClient && !capture->revoked;
    });
    View::CaptureSource* capture = existing != view->m_captureSources.end() ? existing->get() : nullptr;
    if (capture == nullptr) {
      // Retain reusable source resources and live sessions, but reclaim abandoned
      // sources before allocating another scene output.
      for (size_t i = 0; i < view->m_captureSources.size();) {
        if (!umbrielfx_scene_capture_source_destroy_if_unused(view->m_captureSources[i]->source)) {
          ++i;
        }
      }
      wlr_scene_tree* captureTree = view->captureTree();
      if (captureTree == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      const bool hasSharedSource = std::ranges::any_of(view->m_captureSources, [](const auto& source) {
        return source->client == nullptr && !source->revoked;
      });
      if (privateSource
          && !hasSharedSource
          && wl_list_length(&view->m_captureScene->outputs) >= UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS - 1) {
        kLog.warn("window capture source limit reached; reserving a source for native capture");
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      auto entry = std::make_unique<View::CaptureSource>();
      entry->view = view;
      entry->client = sourceClient;
      entry->factor = privateSource ? scaleClient.factor : 1.0F;
      entry->source = wlr_ext_image_capture_source_v1_create_with_scene_node(
          &captureTree->node, wl_display_get_event_loop(self->m_display), self->m_allocator, self->m_renderer
      );
      if (entry->source == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      entry->sourceDestroy.notify = View::onCaptureSourceDestroy;
      wl_signal_add(&entry->source->events.destroy, &entry->sourceDestroy);
      if (entry->client != nullptr) {
        entry->clientDestroy.notify = View::onCaptureClientDestroy;
        wl_client_add_destroy_listener(entry->client, &entry->clientDestroy);
      }
      capture = entry.get();
      view->m_captureSources.push_back(std::move(entry));
    }

    scaleClient.sourceRequested = true;
    view->syncCaptureClip();

    if (Output* output = view->currentOutput()) {
      umbrielfx_scene_capture_source_set_scale(capture->source, output->wlr()->scale * capture->factor);
    }

    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, capture->source);
  }
} // namespace umbriel
