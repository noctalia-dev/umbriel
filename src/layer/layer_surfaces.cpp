#include "layer/layer_surfaces.h"

#include "core/state_events.h"
#include "layer/layer_surface.h"
#include "scene/desktop_output.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  LayerSurfaces::LayerSurfaces(
      SceneContext scene, SessionContext session, ShellMaterial& material, BackgroundEffectManager& backgroundEffects,
      Hooks hooks
  )
      : m_scene(scene), m_session(session), m_material(material), m_backgroundEffects(backgroundEffects),
        m_hooks(std::move(hooks)) {}

  LayerSurfaces::~LayerSurfaces() = default;

  void LayerSurfaces::connect(wl_display* display) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&wlr_layer_shell_v1_create(display, 4)->events.new_surface, &m_newSurface);
  }

  void LayerSurfaces::disconnect() { wl_list_remove(&m_newSurface.link); }

  void LayerSurfaces::onNewSurface(wl_listener* listener, void* data) {
    LayerSurfaces* self = wl_container_of(listener, self, m_newSurface); // NOLINT(modernize-use-auto)
    auto surface = std::make_unique<LayerSurface>(
        *self, static_cast<wlr_layer_surface_v1*>(data), self->m_scene, self->m_session, self->m_material,
        self->m_backgroundEffects
    );
    if (surface->layerSurface() == nullptr) {
      return;
    }
    self->m_surfaces.push_back(std::move(surface));
    self->m_session.events.changed(StateEvent::Layers);
  }

  void LayerSurfaces::remove(const LayerSurface& surface, DesktopOutput* output) {
    std::erase_if(m_surfaces, [&surface](const auto& entry) { return entry.get() == &surface; });
    if (output != nullptr) {
      output->markDirty(Dirty::LayerArrange);
    }
    m_session.events.changed(StateEvent::Layers);
  }

  void LayerSurfaces::clear() { m_surfaces.clear(); }

  LayerSurface* LayerSurfaces::exclusiveKeyboard() const {
    const auto it = std::ranges::find_if(m_surfaces, [](const auto& entry) { return entry->exclusiveKeyboard(); });
    return it != m_surfaces.end() ? it->get() : nullptr;
  }

} // namespace umbriel
