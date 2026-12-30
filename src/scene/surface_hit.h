#pragma once

struct wlr_surface;

namespace umbriel {

  class LayerSurface;
  class View;

  // The client surface at a layout point and the window or layer surface it belongs to. A window that takes no pointer
  // input there is reported without its surface; a surface of neither kind has no owner.
  struct SurfaceHit {
    View* view = nullptr;
    wlr_surface* surface = nullptr;
    double sx = 0; // surface-local
    double sy = 0;
    LayerSurface* layer = nullptr;
  };

} // namespace umbriel
