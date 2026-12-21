#pragma once

struct wl_display;
struct wlr_box;
struct wlr_surface;

namespace umbriel {
  class LayerSurface;
  class Output;

  namespace shellMaterial {
    bool init(wl_display* display);
    bool active(wlr_surface* surface);
    void committed(LayerSurface& layer);
    void reserve(Output& output, const wlr_box& area, wlr_box& usable);
    void update(Output& output);
  } // namespace shellMaterial
} // namespace umbriel
