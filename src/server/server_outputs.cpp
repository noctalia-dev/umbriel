#include "config/resolve.h"
#include "config/store.h"
#include "core/dirty.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/greeter_layout.h"
#include "output/identity.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/hint_rect.h"
#include "server/ipc.h"
#include "server/output_transaction.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cstdlib>
#include <span>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    // The size a virtual output gets without a requested mode: what the backend gives the ones from
    // WLR_HEADLESS_OUTPUTS.
    constexpr unsigned int kHeadlessWidth = 1280;
    constexpr unsigned int kHeadlessHeight = 720;

    wlr_backend* headlessBackend(wlr_backend* backend) {
      if (backend == nullptr || wlr_backend_is_headless(backend)) {
        return backend;
      }
      if (!wlr_backend_is_multi(backend)) {
        return nullptr;
      }
      wlr_backend* headless = nullptr;
      wlr_multi_for_each_backend(
          backend,
          [](wlr_backend* candidate, void* data) {
            if (wlr_backend_is_headless(candidate)) {
              *static_cast<wlr_backend**>(data) = candidate;
            }
          },
          &headless
      );
      return headless;
    }
  } // namespace

  std::string
  Server::createHeadlessOutput(const std::string& name, std::optional<OutputMode> mode, std::string* error) {
    if (!validVirtualOutputName(name)) {
      *error = "invalid output name: " + name + " (use letters, digits, '-', '_' and '.')";
      return {};
    }
    wlr_backend* headless = headlessBackend(m_backend);
    if (headless == nullptr) {
      *error = "no headless backend in this session";
      return {};
    }
    for (const auto& output : m_outputs) {
      if (outputNameMatch(output->identity(), name) != OutputNameMatch::None) {
        *error = "output already exists: " + name;
        return {};
      }
    }
    const unsigned int width = mode.has_value() ? static_cast<unsigned int>(mode->width) : kHeadlessWidth;
    const unsigned int height = mode.has_value() ? static_cast<unsigned int>(mode->height) : kHeadlessHeight;
    m_pendingOutputName = name;
    wlr_output* output = wlr_headless_add_output(headless, width, height);
    m_pendingOutputName.clear();
    if (output == nullptr) {
      *error = "failed to create a headless output";
      return {};
    }
    if (mode.has_value()) {
      // add_output only sets the size. This also supplies the requested refresh, which paces frames, and wins over
      // the mode an output section applied while the output came up.
      if (Output* created = outputFromWlr(output)) {
        created->applyMode(mode->width, mode->height, mode->refreshMHz);
      }
    }
    return output->name != nullptr ? output->name : "";
  }

  bool Server::destroyOutput(const std::string& name, std::string* error) {
    for (const auto& output : m_outputs) {
      if (output->wlr()->name != nullptr && name == output->wlr()->name) {
        // A destroyed DRM or nested output does not come back until the monitor is reconnected.
        if (!wlr_output_is_headless(output->wlr())) {
          *error = "not a virtual output: " + name;
          return false;
        }
        wlr_output_destroy(output->wlr());
        return true;
      }
    }
    *error = "unknown output: " + name;
    return false;
  }

  void Server::arrangeLayers(wlr_output* output) {
    if (Output* out = outputFromWlr(output)) {
      out->markDirty(Dirty::LayerArrange);
    }
  }

  void Server::refreshSurfaceScales() {
    for (const auto& view : m_registry.all()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_layerSurfaces) {
      layer->notifyOutputScale();
    }
  }

  void Server::refreshOutputPolicies() {
    for (const auto& output : m_outputs) {
      output->updateVrr();
      output->updateHdr();
    }
  }

  wlr_output* Server::preferredOutput() const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, m_cursor->wlr()->x, m_cursor->wlr()->y);
    if (output != nullptr && output->enabled) {
      return output;
    }
    // Protocol-disabled outputs leave the layout, while DPMS-off outputs stay
    // mapped. Neither is a live focus, placement, or restoration target.
    for (const auto& entry : m_outputs) {
      if (entry->wlr()->enabled) {
        return entry->wlr();
      }
    }
    return nullptr;
  }

  Output* Server::outputFromWlr(wlr_output* output) const {
    if (output == nullptr) {
      return nullptr;
    }
    if (output->data != nullptr) {
      return static_cast<Output*>(output->data);
    }
    for (const auto& entry : m_outputs) {
      if (entry->wlr() == output) {
        return entry.get();
      }
    }
    return nullptr;
  }

  Output* Server::outputFromName(const std::string& name) const { return findEnabledOutput(m_outputs, name); }

  Output* Server::focusedOutput() const {
    wlr_surface* surface = m_seat->wlr()->keyboard_state.focused_surface;
    if (surface == nullptr) {
      return nullptr;
    }
    if (View* view = View::fromSurface(surface);
        view != nullptr && view->workspace() != nullptr && view->workspace()->group() != nullptr) {
      return view->workspace()->group()->output();
    }
    if (LayerSurface* layer = LayerSurface::fromSurface(surface)) {
      return layer->output();
    }
    return nullptr;
  }

  wlr_box Server::usableAreaAt(double lx, double ly) const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, lx, ly);
    if (output == nullptr) {
      output = preferredOutput();
    }
    if (Output* out = outputFromWlr(output)) {
      wlr_box usable = out->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_outputLayout, output, &fullArea);
    return fullArea;
  }

  void Server::removeOutput(Output* output) {
    m_screenshots.cancelSelection();
    if (m_ipc != nullptr) {
      m_ipc->forgetLiveProducer(*output);
    }
    const bool hadRuntimeEffect = output->screenEffectSlot().runtimeSelector.has_value();
    m_overview->onOutputRemoved(output);
    m_gestures->cancelForOutput(output);
    if (!m_cursor->isPassthrough()) {
      m_cursor->resetMode();
    }
    m_effects.removeOutput(output);
    if (m_insertHint != nullptr && m_insertHint->output() == output) {
      m_insertHint->hideImmediate();
    }
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    {
      wlr_output* dying = output->wlr();
      std::vector<wlr_layer_surface_v1*> toClose;
      for (const auto& ls : m_layerSurfaces) {
        if (ls->layerSurface() != nullptr && ls->layerSurface()->output == dying) {
          toClose.push_back(ls->layerSurface());
        }
      }
      for (wlr_layer_surface_v1* ls : toClose) {
        wlr_layer_surface_v1_destroy(ls);
      }
    }
    // Dropping the snapshot unregisters it and destroys its scene tree.
    std::erase_if(m_closeSnapshots, [this, output](const std::unique_ptr<CloseSnapshot>& snap) {
      if (!snap->animatesOn(output)) {
        return false;
      }
      unregisterAnimatable(snap.get());
      return true;
    });

    Output* fallback = nullptr;
    for (const auto& entry : m_outputs) {
      // Prefer a live monitor: rehoming windows onto a disabled one would
      // strand them off-screen.
      if (entry.get() != output && entry->wlr()->enabled) {
        fallback = entry.get();
        break;
      }
    }

    m_displacement->evacuate(*output, fallback);
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->releaseOutput(output);
    }

    if (m_sessionLock != nullptr) {
      m_sessionLock->forgetOutput(output->wlr());
    }
    std::erase_if(m_outputs, [output](const std::unique_ptr<Output>& entry) { return entry.get() == output; });
    // Undocking must leave a reachable prompt even if the saved layout disabled the lid display.
    if (loginSession() && !m_stopping && !fallback) {
      for (const auto& remaining : m_outputs) {
        if (setOutputEnabled(*remaining, true)) {
          break;
        }
      }
    }
    if (!m_stopping && m_ipc) {
      m_ipc->cancelOutputPreview();
    }
    if (hadRuntimeEffect && !m_stopping) {
      m_effects.prepare(m_renderer);
    }
    markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_sessionLocked) {
      updateLockBlank();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    // Scratchpad and pinned views rehome without going through setWorkspace.
    refreshSurfaceScales();
  }

  void Server::onOutputManagerApply(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerApply);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void Server::onOutputManagerTest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerTest);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void Server::onOutputLayoutChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_outputLayoutChange);
    self->m_screenshots.cancelSelection();
    self->markDirty(Dirty::Backdrop);
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (!self->m_deferOutputManagerConfig) {
      self->updateOutputManagerConfig();
    }
    self->m_cursor->handleOutputLayoutChange();
    if (self->m_xwayland != nullptr) {
      self->m_xwayland->handleOutputLayoutChange();
    }
    if (self->m_eisInput != nullptr) {
      self->m_eisInput->updateOutputs();
    }
    if (self->m_inputCapture != nullptr) {
      self->m_inputCapture->updateOutputs();
    }
  }

  void Server::updateOutputManagerConfig() {
    // Every output state change that output management publishes also changes the IPC output listing.
    scheduleIpcOutputsEvent();
    if (m_inputCapture != nullptr && !m_deferOutputManagerConfig) {
      m_inputCapture->updateOutputs();
    }
    if (m_outputManager == nullptr || m_deferOutputManagerConfig) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled();
      if (wlr_output_layout_output* lo = wlr_output_layout_get(m_outputLayout, output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_outputManager, cfg);
  }

  void Server::finishGreeterLayout() {
    const bool applied = applyGreeterLayout(*m_greeterLayout);
    // A partial reconnect can still be followed by the remaining outputs.
    if (!applied && !m_greeter.login()) {
      m_greeterLayout.reset();
    }
    for (const auto& output : m_outputs) {
      output->finishGreeterLayout(applied);
    }
  }

  bool Server::applyGreeterLayout(const GreeterLayout& layout) {
    if (layout.size() != m_outputs.size()) {
      return false;
    }
    std::unique_ptr<wlr_output_configuration_v1, decltype(&wlr_output_configuration_v1_destroy)> request(
        wlr_output_configuration_v1_create(), wlr_output_configuration_v1_destroy
    );
    if (!request) {
      return false;
    }
    bool changed = false;
    for (const auto& output : m_outputs) {
      auto* device = output->wlr();
      const auto match = matchGreeterHead(layout, output->identity(), device);
      if (!match) {
        return false;
      }
      auto* head = wlr_output_configuration_head_v1_create(request.get(), device);
      if (!head) {
        return false;
      }
      const auto& saved = match->display;
      changed |= saved.enabled != output->desktopEnabled();
      head->state.enabled = saved.enabled;
      if (!saved.enabled) {
        continue;
      }
      auto& state = head->state;
      state.mode = match->mode;
      state.x = saved.x;
      state.y = saved.y;
      state.scale = static_cast<float>(saved.scale);
      state.transform = static_cast<wl_output_transform>(saved.transform);
      const auto box = output->layoutBox();
      changed |= !match->matchesGeometry(*device, {box.x, box.y});
    }
    if (!changed) {
      return true;
    }
    if (!applyOutputManagerConfig(request.release(), false)) {
      kLog.warn("could not apply login display layout");
      return false;
    }
    return true;
  }

  bool Server::initialOutputEnabled(const Output& output) {
    if (const std::optional<bool> override = m_outputEnableOverrides.resolve(output.identity())) {
      return *override;
    }
    return output.configuredEnabled();
  }

  void Server::rememberOutputEnableOverride(const Output& output, bool enabled) {
    m_outputEnableOverrides.remember(output.identity(), enabled);
  }

  bool Server::commitOutputEnabled(Output& target, bool enabled) {
    wlr_output_configuration_v1* config = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(config, output->wlr());
      head->state.enabled = output.get() == &target ? enabled : output->desktopEnabled();
      const wlr_box box = output->layoutBox();
      head->state.x = box.x;
      head->state.y = box.y;
      if (output.get() == &target && enabled) {
        target.stageConfiguredHead(head->state);
      }
    }
    return applyOutputManagerConfig(config, false);
  }

  bool Server::setOutputEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || commitOutputEnabled(output, enabled);
  }

  bool Server::applyOutputManagerConfig(wlr_output_configuration_v1* config, bool testOnly) {
    if (m_stopping || (!testOnly && m_ipc && m_ipc->outputPreviewActive())) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }
    struct RequestedHead {
      wlr_output_configuration_head_v1* head = nullptr;
      Output* output = nullptr;
      bool wasDesktopEnabled = false;
    };
    std::vector<RequestedHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = outputFromWlr(head->state.output)) {
        requested.push_back({.head = head, .output = output, .wasDesktopEnabled = output->desktopEnabled()});
      }
    }

    OutputTransaction transaction(
        m_backend, m_outputLayout, config, {.loginSession = loginSession(), .maskFrames = m_sessionLocked}
    );
    // Commits can synchronously emit layout changes for mode, scale, and transform updates. Suppress those partial
    // configurations until the logical layout transaction is complete.
    m_deferOutputManagerConfig = !testOnly;
    const bool ok = testOnly ? transaction.test() : transaction.commit();

    if (ok && !testOnly) {
      // Make logical enablement authoritative before any callback can refresh
      // configured output policy and accidentally revive a disabled head.
      for (const RequestedHead& entry : requested) {
        if (!loginSession()) {
          rememberOutputEnableOverride(*entry.output, entry.head->state.enabled);
        }
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }

      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      m_overview->forceClose();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }

      // Layout mutations emit synchronously. Add every destination before
      // removing sources, then publish only the finished transaction.
      for (const RequestedHead& entry : requested) {
        if (entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }
      for (const RequestedHead& entry : requested) {
        if (!entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }

      for (const RequestedHead& entry : requested) {
        if (!entry.wasDesktopEnabled || entry.head->state.enabled) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != entry.output && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        m_displacement->evacuate(*entry.output, fallback);
      }
      m_displacement->scheduleRestore();
      markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
      if (m_sessionLocked) {
        updateLockBlank();
      }
      updateIdleInhibit();
      updateColorPreferences();
      m_focus.refocus();
      refreshSurfaceScales();
    }
    m_deferOutputManagerConfig = false;

    if (ok) {
      wlr_output_configuration_v1_send_succeeded(config);
    } else {
      wlr_output_configuration_v1_send_failed(config);
    }
    wlr_output_configuration_v1_destroy(config);

    if (transaction.attempted()) {
      updateOutputManagerConfig();
    }
    return ok;
  }

} // namespace umbriel
