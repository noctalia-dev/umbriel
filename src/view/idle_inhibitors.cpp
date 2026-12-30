#include "view/idle_inhibitors.h"

#include "core/log.h"
#include "core/session_state.h"
#include "layer/layer_surface.h"
#include "scene/desktop_output.h"
#include "view/view.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  struct IdleInhibitors::Watch {
    IdleInhibitors* owner = nullptr;
    wl_listener destroy{};
  };

  IdleInhibitors::IdleInhibitors(wl_display* display, const SessionState& state)
      : m_state(state), m_notifier(wlr_idle_notifier_v1_create(display)),
        m_manager(wlr_idle_inhibit_v1_create(display)) {
    m_newInhibitor.notify = onNewInhibitor;
    wl_signal_add(&m_manager->events.new_inhibitor, &m_newInhibitor);
  }

  IdleInhibitors::~IdleInhibitors() { wl_list_remove(&m_newInhibitor.link); }

  void IdleInhibitors::onNewInhibitor(wl_listener* listener, void* data) {
    IdleInhibitors* self = wl_container_of(listener, self, m_newInhibitor); // NOLINT(modernize-use-auto)
    auto* watch = new Watch{.owner = self};
    watch->destroy.notify = onInhibitorDestroy;
    wl_signal_add(&static_cast<wlr_idle_inhibitor_v1*>(data)->events.destroy, &watch->destroy);
    self->refresh();
  }

  void IdleInhibitors::onInhibitorDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch = wl_container_of(listener, watch, destroy); // NOLINT(modernize-use-auto)
    IdleInhibitors* self = watch->owner;
    wl_list_remove(&watch->destroy.link);
    delete watch;
    self->refresh();
  }

  void IdleInhibitors::refresh() {
    bool inhibited = false;
    wlr_idle_inhibitor_v1* inhibitor;
    wl_list_for_each(inhibitor, &m_manager->inhibitors, link) {
      wlr_surface* root = wlr_surface_get_root_surface(inhibitor->surface);
      if (root == nullptr) {
        continue;
      }

      if (m_state.hidden()) {
        wlr_session_lock_surface_v1* lockSurface = wlr_session_lock_surface_v1_try_from_wlr_surface(root);
        inhibited =
            lockSurface != nullptr && root->mapped && lockSurface->output != nullptr && lockSurface->output->enabled;
      } else if (View* view = View::fromSurface(root)) {
        int x = 0;
        int y = 0;
        inhibited = view->mapped() && wlr_scene_node_coords(&view->sceneTree()->node, &x, &y);
      } else if (wlr_layer_surface_v1* wlrLayer = wlr_layer_surface_v1_try_from_wlr_surface(root)) {
        auto* layer = static_cast<LayerSurface*>(wlrLayer->data);
        DesktopOutput* output = layer != nullptr ? layer->output() : nullptr;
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
    if (inhibited != m_inhibited) {
      m_inhibited = inhibited;
      kLog.debug("idle {}", inhibited ? "inhibited" : "no longer inhibited");
    }
    wlr_idle_notifier_v1_set_inhibited(m_notifier, inhibited);
  }

} // namespace umbriel
