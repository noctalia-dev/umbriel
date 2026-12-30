#include "server/renderer_recovery.h"

#include "core/animation_clock.h"
#include "core/log.h"
#include "core/session_state.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "output/allocator.h"
#include "output/render_device.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "server/backend_manager.h"
#include "view/registry.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  RendererRecovery::RendererRecovery(
      BackendManager& backend, RenderDevice& device, const SessionState& session, const SceneContext& scene,
      const Desktop& desktop, Hooks hooks
  )
      : m_backend(backend), m_device(device), m_session(session), m_scene(scene), m_desktop(desktop),
        m_hooks(std::move(hooks)) {
    wl_list_init(&m_lost.link);
    m_lost.notify = onLost;
  }

  RendererRecovery::~RendererRecovery() {
    if (m_idle != nullptr) {
      wl_event_source_remove(m_idle);
    }
    wl_list_remove(&m_lost.link);
  }

  void RendererRecovery::watch(wl_event_loop* loop) {
    m_loop = loop;
    wl_signal_add(&m_device.renderer()->events.lost, &m_lost);
  }

  void RendererRecovery::onLost(wl_listener* listener, void* /*data*/) {
    RendererRecovery* self;
    self = wl_container_of(listener, self, m_lost);
    self->schedule();
  }

  void RendererRecovery::schedule() {
    if (m_session.stopping() || m_idle != nullptr) {
      return;
    }
    m_idle = wl_event_loop_add_idle(m_loop, onIdle, this);
    if (m_idle == nullptr) {
      kLog.error("could not defer renderer recovery, terminating");
      m_hooks.failed();
    }
  }

  void RendererRecovery::onIdle(void* data) {
    auto* self = static_cast<RendererRecovery*>(data);
    self->m_idle = nullptr;
    if (!self->m_session.stopping()) {
      self->recover();
    }
  }

  void RendererRecovery::recover() {
    kLog.warn("GPU context lost, recreating renderer");

    wlr_renderer* renderer = m_backend.createRenderer();
    if (renderer == nullptr) {
      kLog.error("could not recreate fx_renderer after GPU reset, terminating");
      m_hooks.failed();
      return;
    }
    wlr_allocator* allocator = createAllocator(m_backend.backend(), renderer);
    if (allocator == nullptr) {
      kLog.error("could not recreate allocator after GPU reset, terminating");
      wlr_renderer_destroy(renderer);
      m_hooks.failed();
      return;
    }
    if (!m_backend.verifyOpenDevices("after renderer recovery")) {
      wlr_allocator_destroy(allocator);
      wlr_renderer_destroy(renderer);
      kLog.error("renderer recovery opened an excluded GPU, terminating");
      m_hooks.failed();
      return;
    }

    // Before the swap, so that a second reset during recreation is delivered.
    wl_list_remove(&m_lost.link);
    wl_signal_add(&renderer->events.lost, &m_lost);

    for (const DesktopOutput* output : m_scene.outputs.all()) {
      if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output)) {
        group->slide().cancelReveal();
      }
    }
    m_hooks.cancelScreenshots();
    {
      // The old renderer lives until everything below refers to the new one.
      const RenderDevice::Retired retired = m_device.replace(renderer, allocator);
      rebindEffects();
      // Force a fresh frame so damage tracking rebuilds from scratch.
      for (const DesktopOutput* output : m_scene.outputs.all()) {
        m_device.initOutput(*output->wlr());
        wlr_output_schedule_frame(output->wlr());
      }
      // Window capture sources own private outputs bound to the old renderer.
      for (const auto& view : m_desktop.views.all()) {
        view->capture().initRender(allocator, renderer);
      }
    }

    kLog.info("renderer recreated");
  }

  // What sits still binds here. What animates binds as it ticks, which a frozen clock would skip as a repeat.
  void RendererRecovery::rebindEffects() {
    m_scene.effects.prepare(m_device.renderer());
    for (const auto& layer : m_desktop.layers.all()) {
      if (layer->mapped()) {
        layer->applyConfig();
      }
    }
    for (const auto& view : m_desktop.views.all()) {
      if (view->mapped()) {
        view->effectBindings().sync();
      }
    }
    m_desktop.overview.refreshEffectBindings();
    m_scene.clock.repeatTick();
  }

} // namespace umbriel
