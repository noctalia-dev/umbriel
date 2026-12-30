#include "core/log.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/activation.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/keyboards.h"
#include "server/output_region_capture_protocol.h"
#include "server/pointer_devices.h"
#include "server/server.h"
#include "server/server_internal.h"
#include "server/switches.h"
#include "server/tablet_devices.h"
#include "server/touch_devices.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    struct XdgDecorationWatch {
      wlr_xdg_toplevel_decoration_v1* decoration = nullptr;
      wl_listener requestMode{};
      wl_listener destroy{};
    };

    void applyXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration) {
      if (decoration->toplevel == nullptr) {
        return;
      }
      if (View* view = View::fromSurface(decoration->toplevel->base->surface)) {
        view->setXdgDecoration(decoration);
      }
    }

    void onDecorationRequestMode(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, requestMode);
      applyXdgDecoration(watch->decoration);
    }

    void onDecorationDestroy(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (watch->decoration != nullptr) {
        if (watch->decoration->toplevel != nullptr && watch->decoration->toplevel->base != nullptr) {
          if (View* view = View::fromSurface(watch->decoration->toplevel->base->surface)) {
            view->setXdgDecoration(nullptr);
          }
        }
        watch->decoration->data = nullptr;
      }
      wl_list_remove(&watch->requestMode.link);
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

  View* server_detail::viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel) {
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

  namespace {
    // wlroots sends no frame callbacks to a surface no output draws, such as one in a column scrolled off every output.
    bool hasUndrawnSurface(const View& view) {
      bool undrawn = false;
      wlr_scene_node_for_each_buffer(
          &view.sceneTree()->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* userData) {
            if (buffer->primary_output == nullptr && wlr_scene_surface_try_from_buffer(buffer) != nullptr) {
              *static_cast<bool*>(userData) = true;
            }
          },
          &undrawn
      );
      return undrawn;
    }

    // Behind a session lock or on a powered-off output, every presented window is undrawn. Nobody can see it or
    // anything that waits on it, so it goes without callbacks instead of drawing through the night.
    bool pacesUndrawn(const Server& server, const View& view) {
      const Output* output = view.currentOutput();
      return !server.sessionLocked() && output != nullptr && output->wlr()->enabled && hasUndrawnSurface(view);
    }

    bool needsBackgroundRender(const Server& server, const View& view) {
      return view.mapped() && view.backgroundRender() && (!view.presented() || pacesUndrawn(server, view));
    }

    void sendUndrawnFrameDone(const View& view, timespec& now) {
      wlr_scene_node_for_each_buffer(
          &view.sceneTree()->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* userData) {
            wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
            if (sceneSurface != nullptr && buffer->primary_output == nullptr) {
              wlr_surface_send_frame_done(sceneSurface->surface, static_cast<timespec*>(userData));
            }
          },
          &now
      );
    }
  } // namespace

  // Sends frame callbacks to toplevels off the rendered scene that could not be suspended (see
  // kBackgroundFrameIntervalMs), and to presented ones no output draws while they owe a configure or are X11.
  int Server::onBackgroundFrameTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);

    bool windowWaiting = false;
    for (const auto& view : self->m_registry.all()) {
      // A presented view gets its callbacks from the outputs that draw it, including the outgoing workspace mid-slide,
      // and a background_render view no output draws from its own faster tick. A suspended one gets them only to commit
      // a configure it still owes, such as a resize while hidden.
      if (!view->mapped() || (view->suspended() && !view->configureOutstanding())) {
        continue;
      }
      if (needsBackgroundRender(*self, *view)) {
        continue;
      }
      if (view->presented()) {
        // No output draws a surface clipped off every output, so wlroots sends it no callbacks; tick it while it owes a
        // configure, or a client that renders on the callback never commits it. Tick an X11 window regardless: it
        // cannot be suspended, and without callbacks Xwayland completes each synchronous Present only on its one-second
        // fallback, stalling clients that pace all their drawing on one window.
        if (view->configureOutstanding() || (view->xwayland() && pacesUndrawn(*self, *view))) {
          windowWaiting = true;
          sendUndrawnFrameDone(*view, now);
        }
        continue;
      }
      windowWaiting = true;
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }

    self->m_backgroundFrameTimerArmed = false;
    if (windowWaiting) {
      self->armBackgroundFrameTimer();
    }
    // Scrolling a column off its output schedules no suspension sync, so the faster tick starts from here.
    self->dispatchBackgroundFrames();
    return 0;
  }

  void Server::armBackgroundFrameTimer() {
    // An armed timer keeps its deadline, so a stream of changes cannot postpone the tick.
    if (m_backgroundFrameTimer != nullptr && !m_backgroundFrameTimerArmed) {
      m_backgroundFrameTimerArmed =
          wl_event_source_timer_update(m_backgroundFrameTimer, kBackgroundFrameIntervalMs) == 0;
    }
  }

  namespace {
    // An undrawn background_render window's callback interval: its output's refresh period, or 60 Hz when the output
    // reports none (headless and nested outputs).
    int backgroundRenderIntervalMs(const View& view) {
      const Output* output = view.currentOutput();
      const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
      if (refreshMhz <= 0) {
        return 16;
      }
      return std::max(1, (1'000'000 + refreshMhz / 2) / refreshMhz);
    }
  } // namespace

  int Server::onBackgroundRenderTimer(void* data) {
    static_cast<Server*>(data)->dispatchBackgroundFrames();
    return 0;
  }

  void Server::dispatchBackgroundFrames() {
    if (m_backgroundRenderTimer == nullptr) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t nowMsec = now.tv_sec * 1000 + now.tv_nsec / 1'000'000;
    int delay = 0;
    for (const auto& view : m_registry.all()) {
      std::optional<int64_t>& lastTick = view->m_lastBackgroundTickMsec;
      if (!needsBackgroundRender(*this, *view)) {
        lastTick.reset();
        continue;
      }

      // Recompute the deadline at the current output rate without restarting the clock on every suspension sync.
      const int interval = backgroundRenderIntervalMs(*view);
      if (!lastTick) {
        lastTick = nowMsec;
      } else if (nowMsec >= *lastTick + interval) {
        if (view->presented()) {
          sendUndrawnFrameDone(*view, now);
        } else {
          view->forEachSurface(
              [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
                wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
              },
              &now
          );
        }
        *lastTick += interval;
        if (nowMsec >= *lastTick + interval) {
          *lastTick = nowMsec;
        }
      }
      const int remaining = static_cast<int>(*lastTick + interval - nowMsec);
      delay = delay == 0 ? remaining : std::min(delay, remaining);
    }
    // Zero disarms the timer.
    wl_event_source_timer_update(m_backgroundRenderTimer, delay);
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
    server->dispatchBackgroundFrames();
    server->armBackgroundFrameTimer();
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
    self->m_rendererLostPending = true;
    self->requestRendererRecovery(false);
  }

  void Server::requestRendererRecovery(bool resetOutputs) {
    if (m_stopping) {
      return;
    }
    m_resetOutputsForRendererRecovery = m_resetOutputsForRendererRecovery || resetOutputs;
    if (m_rendererRecoveryIdle != nullptr) {
      return;
    }
    m_rendererRecoveryIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onRendererRecoveryIdle, this);
    if (m_rendererRecoveryIdle == nullptr) {
      kLog.error("could not defer renderer recovery, terminating");
      m_resetOutputsForRendererRecovery = false;
      stop();
    }
  }

  void Server::requestOutputRendererRecovery() { requestRendererRecovery(true); }

  void Server::onRendererRecoveryIdle(void* data) {
    auto* self = static_cast<Server*>(data);
    self->m_rendererRecoveryIdle = nullptr;
    const bool resetOutputs = std::exchange(self->m_resetOutputsForRendererRecovery, false);
    if (self->m_stopping) {
      return;
    }
    if (resetOutputs) {
      if (!self->recoverRendererAndOutputs()) {
        kLog.error("could not recover outputs after recreating renderer and allocator");
      }
      return;
    }
    kLog.warn("GPU context lost, recreating renderer");
    if (!self->recreateRenderer()) {
      self->stop();
    }
  }

  bool Server::recreateRenderer() {
    wlr_renderer* oldRenderer = m_renderer;
    wlr_allocator* oldAllocator = m_allocator;

    wlr_renderer* newRenderer = m_backendManager->createRenderer();
    if (newRenderer == nullptr) {
      kLog.error("could not recreate fx_renderer");
      return false;
    }
    wlr_allocator* newAllocator = createAllocator(m_backend, newRenderer);
    if (newAllocator == nullptr) {
      kLog.error("could not recreate allocator");
      wlr_renderer_destroy(newRenderer);
      return false;
    }
    if (!m_backendManager->verifyOpenDevices("after renderer recovery")) {
      wlr_allocator_destroy(newAllocator);
      wlr_renderer_destroy(newRenderer);
      kLog.error("renderer recovery opened an excluded GPU");
      return false;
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
    m_screenshots.cancel();
    m_renderer = newRenderer;
    m_allocator = newAllocator;
    effectRegistry().prepare(m_renderer);
    for (const auto& layer : m_layerSurfaces) {
      if (layer->mapped()) {
        layer->applyConfig();
      }
    }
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
    const std::vector<wlr_allocator*> oldDisplayGpuAllocators = m_displayGpuAllocators.release();
    for (const auto& output : m_outputs) {
      output->initRender();
      wlr_output_schedule_frame(output->wlr());
    }

    // Toplevel capture sources own private outputs bound to the old renderer; rebind them before it is destroyed.
    for (const auto& view : m_registry.all()) {
      for (const auto& capture : view->m_captureSources) {
        umbrielfx_scene_capture_source_init_render(capture->source, newAllocator, newRenderer);
      }
    }

    for (wlr_allocator* allocator : oldDisplayGpuAllocators) {
      wlr_allocator_destroy(allocator);
    }
    wlr_allocator_destroy(oldAllocator);
    wlr_renderer_destroy(oldRenderer);

    m_rendererLostPending = false;
    kLog.info("renderer recreated");
    return true;
  }

  bool Server::recoverRendererAndOutputs() {
    std::vector<Output*> restore;
    restore.reserve(m_outputs.size());
    for (const auto& output : m_outputs) {
      if (output->wlr() == nullptr) {
        continue;
      }
      if (output->desktopEnabled() && !output->dpmsOff()) {
        restore.push_back(output.get());
      }
      (void)output->disableForRecovery();
    }

    const bool recreated = recreateRenderer();
    if (!recreated) {
      if (m_rendererLostPending) {
        kLog.error("renderer recreation failed after GPU context loss");
        stop();
        return false;
      }
      // Output disabling does not invalidate the existing renderer. If creating its replacement failed, put the
      // outputs back on the old one instead of leaving every display dark.
      kLog.warn("renderer recreation failed; restoring outputs with the existing renderer");
    }

    bool recovered = true;
    for (Output* output : restore) {
      if (!output->restoreAfterRecovery()) {
        recovered = false;
      }
    }
    if (recovered && recreated) {
      kLog.info("recreated renderer and restored {} output(s)", restore.size());
    }
    return recovered;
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
    if (View* view = server_detail::viewForToplevel(*server, toplevel)) {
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
      self->m_keyboards->add(device);
      break;
    case WLR_INPUT_DEVICE_POINTER:
      self->m_pointers->add(device);
      break;
    case WLR_INPUT_DEVICE_TOUCH:
      self->m_touchDevices->add(device);
      break;
    case WLR_INPUT_DEVICE_TABLET:
      self->m_tabletDevices->addTablet(device);
      break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
      self->m_tabletDevices->addPad(device);
      break;
    case WLR_INPUT_DEVICE_SWITCH:
      self->m_switches->add(device);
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
    m_activation->assignLaunchOriginFromEnvironment(adopted);
    return adopted;
  }

  void Server::onSetXdgToplevelIcon(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelIcon);
    const auto* event = static_cast<wlr_xdg_toplevel_icon_manager_v1_set_icon_event*>(data);
    if (View* view = server_detail::viewForToplevel(*self, event->toplevel)) {
      view->setXdgToplevelIcon(event->icon);
    }
  }

  void Server::onSetXdgToplevelTag(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelTag);
    const auto* event = static_cast<wlr_xdg_toplevel_tag_manager_v1_set_tag_event*>(data);
    if (View* view = server_detail::viewForToplevel(*self, event->toplevel)) {
      view->setXdgTag(event->tag != nullptr ? event->tag : "");
    }
  }

  void Server::onNewXdgDialog(wl_listener* /*listener*/, void* data) {
    auto* dialog = static_cast<wlr_xdg_dialog_v1*>(data);
    if (View* view = View::fromSurface(dialog->xdg_toplevel->base->surface)) {
      view->setDialog(dialog);
    }
  }

  bool Server::hasPopupGrab() const {
    const auto* seat = m_seat->wlr();
    wlr_xdg_popup_grab* grab = nullptr;
    wl_list_for_each(grab, &m_xdgShell->popup_grabs, link) {
      if (grab->seat == seat
          && seat->pointer_state.grab == &grab->pointer_grab
          && seat->keyboard_state.grab == &grab->keyboard_grab) {
        return true;
      }
    }
    return false;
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
    applyXdgDecoration(decoration);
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
      self->m_keyboards->add(&keyboard->keyboard.base);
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
    server->m_keyboards->add(device);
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
    self->m_pointers->addVirtual(*static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(data));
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
    if (watch->output == nullptr) {
      // A region source shares its output's frames, so it counts as capturing that output.
      watch->output = OutputRegionCaptureProtocol::outputFromSource(session->source);
    }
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
        if (Workspace* workspace = workspaceFromHandle(request->activate.workspace);
            workspace != nullptr && workspace->group() != nullptr) {
          workspace->group()->activate(workspace);
          m_focus.refocus(workspace->group()->output());
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE: {
        if (Workspace* workspace = workspaceFromHandle(request->deactivate.workspace);
            workspace != nullptr && workspace->group() != nullptr) {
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
    if (workspace->group() == nullptr) {
      const auto it = std::ranges::find_if(m_unattachedWorkspaces, [workspace](const auto& entry) {
        return entry.get() == workspace;
      });
      return it != m_unattachedWorkspaces.end() ? workspace : nullptr;
    }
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
      return output->desktopEnabled() && !output->dpmsOff() && output->wlr() != nullptr && output->wlr()->enabled;
    });
    if (anyPowered) {
      return;
    }
    for (const auto& output : m_outputs) {
      if (output->wlr() != nullptr && output->desktopEnabled() && (output->dpmsOff() || !output->wlr()->enabled)) {
        (void)output->setPowered(true);
      }
    }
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
    if (m_ipc) {
      m_ipc->cancelOutputPreview();
    }
    m_outputs.push_back(std::make_unique<Output>(*this, output));
    // DRM reports resumed connectors one at a time. Validate the whole batch before the first frame.
    if (m_greeterLayout && m_greeter.login() && !m_greeterLayoutIdle) {
      m_greeterLayoutIdle = wl_event_loop_add_idle(
          wl_display_get_event_loop(m_display),
          [](void* data) {
            auto* server = static_cast<Server*>(data);
            server->m_greeterLayoutIdle = nullptr;
            if (!server->stopping()) {
              server->finishGreeterLayout();
            }
          },
          this
      );
      if (!m_greeterLayoutIdle) {
        finishGreeterLayout();
      }
    }
    reconcileDeclaredWorkspaces();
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

  void Server::onKeyboardFocusChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_keyboardFocusChange);
    // wlroots updates keyboard_state.focused_surface before emitting focus_change.
    self->cursor()->syncConstraintWithKeyboardFocus();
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
    WorkspaceGroup* group = nullptr;
    if (Workspace* workspace = view->workspace()) {
      group = workspace->group();
      // Pruning can renumber workspaces and refresh capture protection across the entire view registry.
      replacement = workspace->removeView(view, false);
      view->detachWorkspace();
    }
    const bool restoreAfterRemoval = view->displacedHome().has_value();
    m_cursor->forgetView(view);
    m_focus.forgetView(view);
    m_registry.remove(view);
    if (group != nullptr) {
      group->reconcileDynamic();
    }
    if (restoreAfterRemoval) {
      scheduleDisplacedViewRestore();
    }
    if (hadKeyboardFocus) {
      m_keyboards->notifyClearFocus();
      // A scratchpad's replacement can be a window its single-window mode is not showing.
      if (replacement != nullptr && replacement->onActiveWorkspace()) {
        m_focus.focusView(replacement);
      } else {
        m_focus.refocus(group != nullptr ? group->output() : nullptr);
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
