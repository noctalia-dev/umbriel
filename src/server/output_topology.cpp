#include "server/output_topology.h"

#include "config/resolve.h"
#include "config/store.h"
#include "core/dirty.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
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
    constexpr Logger kLog("output");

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

  OutputTopology::OutputTopology(Server& server) : m_server(server) {}

  OutputTopology::~OutputTopology() = default;

  void OutputTopology::createLayout() {
    m_layout = wlr_output_layout_create(m_server.display());
    wlr_xdg_output_manager_v1_create(m_server.display(), m_layout);
  }

  void OutputTopology::connectManager() {
    // Create the manager so apply/test listeners stay wired, but leave heads empty (see publish).
    // Advertising a full configuration on bind currently takes down the desktop shell from this flake.
    m_manager = wlr_output_manager_v1_create(m_server.display());
    m_apply.notify = onApply;
    wl_signal_add(&m_manager->events.apply, &m_apply);
    m_test.notify = onTest;
    wl_signal_add(&m_manager->events.test, &m_test);
  }

  void OutputTopology::watchLayout() {
    m_layoutChange.notify = onLayoutChange;
    wl_signal_add(&m_layout->events.change, &m_layoutChange);
  }

  void OutputTopology::disconnect() {
    wl_list_remove(&m_apply.link);
    wl_list_remove(&m_test.link);
    wl_list_remove(&m_layoutChange.link);
    if (m_greeterLayoutIdle != nullptr) {
      wl_event_source_remove(m_greeterLayoutIdle);
      m_greeterLayoutIdle = nullptr;
    }
  }

  void OutputTopology::clear() { m_outputs.clear(); }

  Output* OutputTopology::evacuationTarget(const Output& leaving) const {
    const auto it = std::ranges::find_if(m_outputs, [&leaving](const auto& output) {
      return output.get() != &leaving && output->desktopEnabled() && output->wlr()->enabled;
    });
    return it != m_outputs.end() ? it->get() : nullptr;
  }

  Output* OutputTopology::at(double lx, double ly) const {
    return fromWlr(wlr_output_layout_output_at(m_layout, lx, ly));
  }

  bool OutputTopology::applyConfig() {
    bool applied = true;
    m_deferPublish = true;
    for (const auto& output : m_outputs) {
      if (!output->applyOutputState()) {
        applied = false;
      }
    }
    m_deferPublish = false;
    for (const auto& output : m_outputs) {
      if (!output->desktopEnabled()) {
        m_server.workspaceDisplacement().evacuate(*output, evacuationTarget(*output));
      }
    }
    m_server.workspaceDisplacement().scheduleRestore();
    publish();
    // A disabled output must not keep keyboard focus: pull it onto a live one.
    m_server.focus().refocus();
    // Scale may have changed; every surface must hear about it or scale-aware
    // clients keep mapping input with the stale scale.
    refreshSurfaceScales();
    return applied;
  }

  std::string
  OutputTopology::createHeadless(const std::string& name, std::optional<OutputMode> mode, std::string* error) {
    if (!validVirtualOutputName(name)) {
      *error = "invalid output name: " + name + " (use letters, digits, '-', '_' and '.')";
      return {};
    }
    wlr_backend* headless = headlessBackend(m_server.backend());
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
    m_pendingName = name;
    wlr_output* output = wlr_headless_add_output(headless, width, height);
    m_pendingName.clear();
    if (output == nullptr) {
      *error = "failed to create a headless output";
      return {};
    }
    if (mode.has_value()) {
      // add_output only sets the size. This also supplies the requested refresh, which paces frames, and wins over
      // the mode an output section applied while the output came up.
      if (Output* created = fromWlr(output)) {
        created->applyMode(mode->width, mode->height, mode->refreshMHz);
      }
    }
    return output->name != nullptr ? output->name : "";
  }

  bool OutputTopology::destroy(const std::string& name, std::string* error) {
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

  void OutputTopology::refreshSurfaceScales() {
    for (const auto& view : m_server.views()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_server.layerSurfaces()) {
      layer->notifyOutputScale();
    }
  }

  void OutputTopology::refreshPolicies() {
    for (const auto& output : m_outputs) {
      output->updateVrr();
      output->updateHdr();
    }
  }

  wlr_output* OutputTopology::preferredWlr() const {
    wlr_output* output =
        wlr_output_layout_output_at(m_layout, m_server.cursor()->wlr()->x, m_server.cursor()->wlr()->y);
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

  Output* OutputTopology::preferred() const { return fromWlr(preferredWlr()); }

  Output* OutputTopology::named(std::string_view name) const { return findEnabledOutput(m_outputs, name); }

  Output* OutputTopology::fromWlr(wlr_output* output) const {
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

  Output* OutputTopology::focused() const {
    wlr_surface* surface = m_server.seat()->wlr()->keyboard_state.focused_surface;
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

  wlr_box OutputTopology::usableAreaAt(double lx, double ly) const {
    wlr_output* output = wlr_output_layout_output_at(m_layout, lx, ly);
    if (output == nullptr) {
      output = preferredWlr();
    }
    if (Output* out = fromWlr(output)) {
      wlr_box usable = out->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_layout, output, &fullArea);
    return fullArea;
  }

  void OutputTopology::remove(Output* output) {
    m_server.screenshots().cancelSelection();
    if (m_server.ipc() != nullptr) {
      m_server.ipc()->forgetLiveProducer(*output);
    }
    const bool hadRuntimeEffect = output->screenEffectSlot().runtimeSelector.has_value();
    m_server.overview()->onOutputRemoved(output);
    m_server.gestures()->cancelForOutput(output);
    if (!m_server.cursor()->grab().isPassthrough()) {
      m_server.cursor()->grab().reset();
    }
    m_server.effects().removeOutput(output);
    m_server.hideInsertHint(output);
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    {
      wlr_output* dying = output->wlr();
      std::vector<wlr_layer_surface_v1*> toClose;
      for (const auto& ls : m_server.layerSurfaces()) {
        if (ls->layerSurface() != nullptr && ls->layerSurface()->output == dying) {
          toClose.push_back(ls->layerSurface());
        }
      }
      for (wlr_layer_surface_v1* ls : toClose) {
        wlr_layer_surface_v1_destroy(ls);
      }
    }
    m_server.closeSnapshots().drop(*output);

    Output* fallback = evacuationTarget(*output);
    m_server.workspaceDisplacement().evacuate(*output, fallback);
    m_server.scratchpadManager()->releaseOutput(output);

    if (m_server.lock().session() != nullptr) {
      m_server.lock().session()->forgetOutput(output->wlr());
    }
    std::erase_if(m_outputs, [output](const std::unique_ptr<Output>& entry) { return entry.get() == output; });
    // Undocking must leave a reachable prompt even if the saved layout disabled the lid display.
    if (m_server.loginSession() && !m_server.stopping() && !fallback) {
      for (const auto& remaining : m_outputs) {
        if (setEnabled(*remaining, true)) {
          break;
        }
      }
    }
    if (!m_server.stopping() && m_server.ipc()) {
      m_server.ipc()->cancelOutputPreview();
    }
    if (hadRuntimeEffect && !m_server.stopping()) {
      m_server.effects().prepare(m_server.renderer());
    }
    m_server.markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_server.lock().active()) {
      m_server.lock().updateBlank();
    }
    if (m_server.lock().session() != nullptr) {
      m_server.lock().session()->outputsChanged();
    }
    publish();
    // Scratchpad and pinned views rehome without going through setWorkspace.
    refreshSurfaceScales();
  }

  void OutputTopology::onApply(wl_listener* listener, void* data) {
    OutputTopology* self;
    self = wl_container_of(listener, self, m_apply);
    self->apply(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void OutputTopology::onTest(wl_listener* listener, void* data) {
    OutputTopology* self;
    self = wl_container_of(listener, self, m_test);
    self->apply(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void OutputTopology::onLayoutChange(wl_listener* listener, void* /*data*/) {
    OutputTopology* self;
    self = wl_container_of(listener, self, m_layoutChange);
    self->m_server.screenshots().cancelSelection();
    self->m_server.markDirty(Dirty::Backdrop);
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (!self->m_deferPublish) {
      self->publish();
    }
    self->m_server.cursor()->handleOutputLayoutChange();
    if (self->m_server.xwayland() != nullptr) {
      self->m_server.xwayland()->handleOutputLayoutChange();
    }
    if (self->m_server.eisInput() != nullptr) {
      self->m_server.eisInput()->updateOutputs();
    }
    if (self->m_server.inputCapture() != nullptr) {
      self->m_server.inputCapture()->updateOutputs();
    }
  }

  void OutputTopology::publish() {
    // Every output state change that output management publishes also changes the IPC output listing.
    m_server.scheduleIpcOutputsEvent();
    if (m_server.inputCapture() != nullptr && !m_deferPublish) {
      m_server.inputCapture()->updateOutputs();
    }
    if (m_manager == nullptr || m_deferPublish) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled();
      if (wlr_output_layout_output* lo = wlr_output_layout_get(m_layout, output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_manager, cfg);
  }

  void OutputTopology::finishGreeterLayout() {
    const bool applied = applyGreeterLayout(*m_greeterLayout);
    // A partial reconnect can still be followed by the remaining outputs.
    if (!applied && !m_server.lock().login()) {
      m_greeterLayout.reset();
    }
    for (const auto& output : m_outputs) {
      output->finishGreeterLayout(applied);
    }
  }

  bool OutputTopology::applyGreeterLayout(const GreeterLayout& layout) {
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
    if (!apply(request.release(), false)) {
      kLog.warn("could not apply login display layout");
      return false;
    }
    return true;
  }

  bool OutputTopology::initialEnabled(const Output& output) {
    if (const std::optional<bool> override = m_enableOverrides.resolve(output.identity())) {
      return *override;
    }
    return output.configuredEnabled();
  }

  bool OutputTopology::commitEnabled(Output& target, bool enabled) {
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
    return apply(config, false);
  }

  bool OutputTopology::setEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || commitEnabled(output, enabled);
  }

  bool OutputTopology::apply(wlr_output_configuration_v1* config, bool testOnly) {
    if (m_server.stopping() || (!testOnly && m_server.ipc() && m_server.ipc()->outputPreviewActive())) {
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
      if (Output* output = fromWlr(head->state.output)) {
        requested.push_back({.head = head, .output = output, .wasDesktopEnabled = output->desktopEnabled()});
      }
    }

    OutputTransaction transaction(
        m_server.backend(), m_layout, config,
        {.loginSession = m_server.loginSession(), .maskFrames = m_server.lock().active()}
    );
    // Commits can synchronously emit layout changes for mode, scale, and transform updates. Suppress those partial
    // configurations until the logical layout transaction is complete.
    m_deferPublish = !testOnly;
    const bool ok = testOnly ? transaction.test() : transaction.commit();

    if (ok && !testOnly) {
      // Make logical enablement authoritative before any callback can refresh
      // configured output policy and accidentally revive a disabled head.
      for (const RequestedHead& entry : requested) {
        if (!m_server.loginSession()) {
          m_enableOverrides.remember(entry.output->identity(), entry.head->state.enabled);
        }
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }

      m_server.cursor()->grab().cancelLayoutInteraction();
      m_server.gestures()->cancelForLayoutChange();
      m_server.overview()->forceClose();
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
        m_server.workspaceDisplacement().evacuate(*entry.output, evacuationTarget(*entry.output));
      }
      m_server.workspaceDisplacement().scheduleRestore();
      m_server.markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
      if (m_server.lock().active()) {
        m_server.lock().updateBlank();
      }
      m_server.updateIdleInhibit();
      m_server.updateColorPreferences();
      m_server.focus().refocus();
      refreshSurfaceScales();
    }
    m_deferPublish = false;

    if (ok) {
      wlr_output_configuration_v1_send_succeeded(config);
    } else {
      wlr_output_configuration_v1_send_failed(config);
    }
    wlr_output_configuration_v1_destroy(config);

    if (transaction.attempted()) {
      publish();
    }
    return ok;
  }

  void OutputTopology::add(wlr_output* output) {
    if (!m_pendingName.empty()) {
      // Before the Output exists: adding it to the layout advertises the name to clients, and it cannot change after.
      wlr_output_set_name(output, m_pendingName.c_str());
    }
    if (m_server.ipc()) {
      m_server.ipc()->cancelOutputPreview();
    }
    m_outputs.push_back(std::make_unique<Output>(m_server, output));
    // DRM reports resumed connectors one at a time. Validate the whole batch before the first frame.
    if (m_greeterLayout && m_server.lock().login() && !m_greeterLayoutIdle) {
      m_greeterLayoutIdle = wl_event_loop_add_idle(
          wl_display_get_event_loop(m_server.display()),
          [](void* data) {
            auto* self = static_cast<OutputTopology*>(data);
            self->m_greeterLayoutIdle = nullptr;
            if (!self->m_server.stopping()) {
              self->finishGreeterLayout();
            }
          },
          this
      );
      if (!m_greeterLayoutIdle) {
        finishGreeterLayout();
      }
    }
    m_server.workspaceInventory().reconcileDeclared();
    m_server.workspaceDisplacement().scheduleRestore();
    m_server.markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_server.lock().active()) {
      m_server.lock().updateBlank();
      m_server.sceneRoots().raiseLock();
    }
    if (m_server.lock().session() != nullptr) {
      m_server.lock().session()->outputsChanged();
    }
    publish();
    refreshSurfaceScales();
  }

  void OutputTopology::wake() {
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

} // namespace umbriel
