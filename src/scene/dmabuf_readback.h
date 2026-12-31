#pragma once

#include <cairo.h>
#include <memory>

struct wlr_box;
struct wlr_dmabuf_attributes;
struct wlr_renderer;

namespace umbriel {
  using CairoSurface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;

  // Reads the pixels of `source` back from the GPU as RGBA bytes, whatever the cairo format says. The fourth byte is
  // undefined without `alpha`. Null when the buffer cannot be read.
  CairoSurface
  readDmabuf(wlr_renderer* renderer, wlr_dmabuf_attributes& dma, const wlr_box& source, bool alpha = false);
} // namespace umbriel
