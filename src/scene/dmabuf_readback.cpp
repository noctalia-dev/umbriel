#include "scene/dmabuf_readback.h"

#include "wlr.h"

#include <cstdint>
#include <drm_fourcc.h>

extern "C" {
#include <wlr/render/dmabuf.h>
}

namespace umbriel {
  CairoSurface readDmabuf(wlr_renderer* renderer, wlr_dmabuf_attributes& dma, const wlr_box& source, bool alpha) {
    CairoSurface surface(nullptr, cairo_surface_destroy);
    std::unique_ptr<wlr_texture, decltype(&wlr_texture_destroy)> texture(
        wlr_texture_from_dmabuf(renderer, &dma), wlr_texture_destroy
    );
    if (!texture) {
      return surface;
    }
    surface.reset(
        cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, source.width, source.height)
    );
    // Read RGBA, available on every GLES renderer. Scaling treats all three color
    // channels identically and the encoder drops the unused fourth byte.
    const wlr_texture_read_pixels_options options{
        .data = cairo_image_surface_get_data(surface.get()),
        .format = DRM_FORMAT_ABGR8888,
        .stride = static_cast<uint32_t>(cairo_image_surface_get_stride(surface.get())),
        .dst_x = 0,
        .dst_y = 0,
        .src_box = source,
    };
    if (options.data == nullptr || !wlr_texture_read_pixels(texture.get(), &options)) {
      surface.reset();
    } else {
      cairo_surface_mark_dirty(surface.get());
    }
    return surface;
  }
} // namespace umbriel
