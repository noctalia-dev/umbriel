#include "output/output_topology.h"

#include "core/dirty.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "output/output.h"
#include "output/output_transaction.h"
#include "overview/overview.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <utility>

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

  struct OutputTopology::RequestedHead {
    const wlr_output_head_v1_state& state;
    Output& output;
    bool wasEnabled;
  };

  OutputTopology::OutputTopology(
      const SceneContext& scene, const SessionContext& session, const Desktop& desktop,
      WorkspaceDisplacement& displacement, FocusManager& focus, Hooks hooks
  )
      : m_scene(scene), m_session(session), m_desktop(desktop), m_displacement(displacement), m_focus(focus),
        m_hooks(std::move(hooks)), m_preview(*this, std::move(m_hooks.preview)) {}

  OutputTopology::~OutputTopology() = default;

  void OutputTopology::createLayout(wl_display* display) {
    wlr_output_layout* layout = wlr_output_layout_create(display);
    wlr_xdg_output_manager_v1_create(display, layout);
    m_scene.outputs.setLayout(layout);
  }

  void OutputTopology::connect(wl_display* display, wlr_backend* backend) {
    m_backend = backend;
    // Create the manager so apply/test listeners stay wired, but leave heads empty (see publish).
    // Advertising a full configuration on bind currently takes down the desktop shell from this flake.
    m_manager = wlr_output_manager_v1_create(display);
    m_apply.notify = onApply;
    wl_signal_add(&m_manager->events.apply, &m_apply);
    m_test.notify = onTest;
    wl_signal_add(&m_manager->events.test, &m_test);
  }

  void OutputTopology::watchLayout() {
    m_layoutChange.notify = onLayoutChange;
    wl_signal_add(&m_scene.outputs.layout()->events.change, &m_layoutChange);
  }

  void OutputTopology::disconnect() {
    wl_list_remove(&m_apply.link);
    wl_list_remove(&m_test.link);
    wl_list_remove(&m_layoutChange.link);
    if (m_greeterPlacementIdle != nullptr) {
      wl_event_source_remove(m_greeterPlacementIdle);
      m_greeterPlacementIdle = nullptr;
    }
  }

  void OutputTopology::clear() {
    m_preview.abandon();
    while (!m_outputs.empty()) {
      // Workspace destructors reparent leftover views onto the global trees, so the group goes before the output's own.
      m_desktop.workspaces.removeGroup(*m_outputs.front());
      m_outputs.erase(m_outputs.begin());
    }
  }

  void OutputTopology::evacuate(Output& leaving) {
    const auto target = std::ranges::find_if(m_outputs, [&leaving](const auto& output) {
      return output.get() != &leaving && output->desktopEnabled() && output->wlr()->enabled;
    });
    m_displacement.evacuate(leaving, target != m_outputs.end() ? target->get() : nullptr);
  }

  bool OutputTopology::applyConfig() {
    bool applied = true;
    m_deferPublish = true;
    for (const auto& output : m_outputs) {
      if (!output->applySettings()) {
        applied = false;
      }
    }
    m_deferPublish = false;
    for (const auto& output : m_outputs) {
      if (!output->desktopEnabled()) {
        evacuate(*output);
      }
    }
    m_displacement.scheduleRestore();
    publish();
    // A disabled output must not keep keyboard focus: pull it onto a live one.
    m_focus.refocus();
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
      if (Output* created = Output::from(DesktopOutput::from(output))) {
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
    for (const auto& view : m_desktop.views.all()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_desktop.layers.all()) {
      layer->notifyOutputScale();
    }
  }

  void OutputTopology::add(wlr_output* wlr) {
    if (!m_pendingName.empty()) {
      // Before the Output exists: adding it to the layout advertises the name to clients, and it cannot change after.
      wlr_output_set_name(wlr, m_pendingName.c_str());
    }
    m_preview.cancel();
    std::unique_ptr<Output> created = m_hooks.create(wlr);
    Output& output = *created;
    const std::optional<GreeterHead> greeter =
        m_greeterLayout ? matchGreeterHead(*m_greeterLayout, output.identity(), wlr) : std::nullopt;
    output.start(initialEnabled(output), greeter ? &*greeter : nullptr);
    m_hooks.started(output);
    m_outputs.push_back(std::move(created));
    if (m_greeterLayout && m_greeterPlaced) {
      scheduleGreeterPlacement(wlr->event_loop);
    }
    m_desktop.workspaces.reconcileDeclared();
    m_displacement.scheduleRestore();
    m_hooks.membershipChanged();
    publish();
    refreshSurfaceScales();
  }

  void OutputTopology::remove(Output& output) {
    const bool hadRuntimeEffect = output.effects().screenSlot().runtimeSelector.has_value();
    m_hooks.leaving(output);
    m_scene.effects.removeOutput(&output);
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    std::vector<wlr_layer_surface_v1*> stranded;
    for (const auto& layer : m_desktop.layers.all()) {
      if (layer->layerSurface() != nullptr && layer->layerSurface()->output == output.wlr()) {
        stranded.push_back(layer->layerSurface());
      }
    }
    for (wlr_layer_surface_v1* surface : stranded) {
      wlr_layer_surface_v1_destroy(surface);
    }
    m_scene.closeSnapshots.drop(output);

    evacuate(output);
    m_desktop.scratchpads.releaseOutput(&output);
    m_hooks.evacuated(output);
    m_desktop.workspaces.removeGroup(output);
    std::erase_if(m_outputs, [&output](const std::unique_ptr<Output>& entry) { return entry.get() == &output; });

    const bool stopping = m_session.state.stopping();
    // Undocking must leave a reachable prompt even if the saved layout disabled the lid display.
    if (m_session.state.login() && !stopping && std::ranges::none_of(m_outputs, [](const auto& remaining) {
          return remaining->desktopEnabled() && remaining->wlr()->enabled;
        })) {
      (void)std::ranges::any_of(m_outputs, [this](const auto& remaining) { return setEnabled(*remaining, true); });
    }
    if (!stopping) {
      m_preview.cancel();
      if (hadRuntimeEffect) {
        m_scene.effects.prepare(m_scene.effects.renderer());
      }
    }
    m_hooks.membershipChanged();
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
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    self->publish();
    self->m_hooks.layoutChanged();
  }

  void OutputTopology::publish() {
    // Every output state change that output management publishes also changes the IPC output listing.
    m_session.events.changed(StateEvent::Outputs);
    if (m_deferPublish) {
      return;
    }
    m_hooks.published();
    if (m_manager == nullptr) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled();
      if (wlr_output_layout_output* placed = wlr_output_layout_get(m_scene.outputs.layout(), output->wlr())) {
        head->state.x = placed->x;
        head->state.y = placed->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_manager, cfg);
  }

  void OutputTopology::placeForGreeter() {
    if (!m_greeterLayout) {
      return;
    }
    const bool applied = applyGreeterLayout(*m_greeterLayout);
    // Once the greeter runs, a partial reconnect can still be followed by the remaining outputs.
    if (!applied && !m_greeterPlaced) {
      m_greeterLayout.reset();
    }
    m_greeterPlaced = true;
    for (const auto& output : m_outputs) {
      output->finishGreeterLayout(applied);
    }
  }

  // DRM reports resumed connectors one at a time. Validate the whole batch before the first frame.
  void OutputTopology::scheduleGreeterPlacement(wl_event_loop* loop) {
    if (m_greeterPlacementIdle != nullptr) {
      return;
    }
    m_greeterPlacementIdle = wl_event_loop_add_idle(
        loop,
        [](void* data) {
          auto* self = static_cast<OutputTopology*>(data);
          self->m_greeterPlacementIdle = nullptr;
          if (!self->m_session.state.stopping()) {
            self->placeForGreeter();
          }
        },
        this
    );
    if (m_greeterPlacementIdle == nullptr) {
      placeForGreeter();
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
    return m_enableOverrides.resolve(output.identity()).value_or(output.settings().enabled());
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
        target.settings().stageHead(head->state);
      }
    }
    return apply(config, false);
  }

  bool OutputTopology::setEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || commitEnabled(output, enabled);
  }

  bool OutputTopology::setPowered(Output& output, bool powered) {
    if (output.desktopEnabled() && output.dpmsOff() == !powered) {
      return true;
    }
    if (!output.setPowered(powered)) {
      return false;
    }
    if (powered) {
      m_displacement.scheduleRestore();
    }
    publish();
    return true;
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
        (void)setPowered(*output, true);
      }
    }
  }

  bool OutputTopology::apply(wlr_output_configuration_v1* config, bool testOnly) {
    if (m_session.state.stopping() || (!testOnly && m_preview.active())) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }
    std::vector<RequestedHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = Output::from(DesktopOutput::from(head->state.output))) {
        requested.push_back({.state = head->state, .output = *output, .wasEnabled = output->desktopEnabled()});
      }
    }

    OutputTransaction transaction(
        m_backend, m_scene.outputs.layout(), config,
        {
            .loginSession = m_session.state.login(),
            .maskFrames = m_session.state.hidden(),
#ifdef UMBRIEL_HARNESS
            .failingCommits = &m_failingCommits,
#endif
        }
    );
    // Commits can synchronously emit layout changes for mode, scale, and transform updates. Suppress those partial
    // configurations until the logical layout transaction is complete.
    m_deferPublish = !testOnly;
    const bool ok = testOnly ? transaction.test() : transaction.commit();
    if (ok && !testOnly) {
      adopt(requested);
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

  void OutputTopology::adopt(const std::vector<RequestedHead>& requested) {
    // Make logical enablement authoritative before any callback can refresh
    // configured output policy and accidentally revive a disabled head.
    for (const RequestedHead& head : requested) {
      if (!m_session.state.login()) {
        m_enableOverrides.remember(head.output.identity(), head.state.enabled);
      }
      head.output.adoptEnabled(head.state.enabled);
    }

    m_hooks.endInteractions();
    m_desktop.overview.forceClose();
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output.get())) {
        group->slideFinish();
      }
    }

    // Layout mutations emit synchronously. Add every destination before
    // removing sources, then publish only the finished transaction.
    for (const bool joining : {true, false}) {
      for (const RequestedHead& head : requested) {
        if (head.state.enabled == joining) {
          head.output.adoptLayout(head.state.x, head.state.y);
        }
      }
    }
    for (const RequestedHead& head : requested) {
      if (head.wasEnabled && !head.state.enabled) {
        evacuate(head.output);
      }
    }
    m_displacement.scheduleRestore();
    m_hooks.membershipChanged();
    m_focus.refocus();
    refreshSurfaceScales();
  }

} // namespace umbriel
