#include "layer/layer_surfaces.h"

#include "layer/layer_surface.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  LayerSurfaces::LayerSurfaces() = default;

  LayerSurfaces::~LayerSurfaces() = default;

  void LayerSurfaces::add(std::unique_ptr<LayerSurface> surface) { m_surfaces.push_back(std::move(surface)); }

  void LayerSurfaces::remove(const LayerSurface& surface) {
    std::erase_if(m_surfaces, [&surface](const auto& entry) { return entry.get() == &surface; });
  }

  void LayerSurfaces::clear() { m_surfaces.clear(); }

  LayerSurface* LayerSurfaces::exclusiveKeyboard() const {
    const auto it = std::ranges::find_if(m_surfaces, [](const auto& entry) { return entry->exclusiveKeyboard(); });
    return it != m_surfaces.end() ? it->get() : nullptr;
  }

} // namespace umbriel
