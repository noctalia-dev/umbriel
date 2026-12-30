#pragma once

#include <memory>
#include <span>
#include <vector>

namespace umbriel {

  class LayerSurface;

  // Owns every layer-shell surface, in the order they appeared.
  class LayerSurfaces {
  public:
    LayerSurfaces();
    ~LayerSurfaces();

    LayerSurfaces(const LayerSurfaces&) = delete;
    LayerSurfaces& operator=(const LayerSurfaces&) = delete;

    std::span<const std::unique_ptr<LayerSurface>> all() const { return m_surfaces; }
    void add(std::unique_ptr<LayerSurface> surface);
    void remove(const LayerSurface& surface);
    void clear();

    // The surface holding exclusive keyboard focus, if any. While one exists it owns the seat and views only get
    // chrome, not the keyboard.
    LayerSurface* exclusiveKeyboard() const;

  private:
    std::vector<std::unique_ptr<LayerSurface>> m_surfaces;
  };

} // namespace umbriel
