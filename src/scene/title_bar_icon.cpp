#include "scene/title_bar_icon.h"

#include "scene/cairo_buffer.h"

#include <algorithm>
#include <cairo.h>
#include <drm_fourcc.h>
#include <limits>

namespace umbriel {
  wlr_buffer* renderAppIcon(void* data, int width, int height, size_t stride, uint32_t format, int pixels) {
    if (data == nullptr
        || width <= 0
        || height <= 0
        || pixels <= 0
        || pixels > 1024
        || stride < static_cast<size_t>(width) * sizeof(uint32_t)
        || stride > std::numeric_limits<int>::max()
        || (format != DRM_FORMAT_ARGB8888 && format != DRM_FORMAT_XRGB8888)) {
      return nullptr;
    }
    auto* source = cairo_image_surface_create_for_data(
        static_cast<unsigned char*>(data), format == DRM_FORMAT_ARGB8888 ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24,
        width, height, static_cast<int>(stride)
    );
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixels, pixels);
    auto* cr = cairo_create(surface);
    const double scale = static_cast<double>(pixels) / std::max(width, height);
    cairo_translate(cr, (pixels - width * scale) / 2, (pixels - height * scale) / 2);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, source, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);
    const bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_destroy(source);
    if (!ok) {
      cairo_surface_destroy(surface);
      return nullptr;
    }
    return createCairoBuffer(surface);
  }

  TitleBarGlyph titleBarGlyph(int button, int size, double stroke) {
    const double side = std::max(1, button);
    TitleBarGlyph glyph;
    if (size > 0) {
      glyph.size = std::min(1.0, size / side);
    }
    if (stroke > 0.0) {
      glyph.stroke = stroke / side;
    }
    return glyph;
  }

  wlr_buffer*
  renderTitleBarIcon(TitleBarButton button, int pixels, const std::array<float, 4>& color, const TitleBarGlyph& glyph) {
    pixels = std::max(1, pixels);
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixels, pixels);
    cairo_t* cr = cairo_create(surface);
    cairo_scale(cr, pixels, pixels);
    cairo_set_source_rgba(cr, color[0], color[1], color[2], color[3]);
    cairo_set_line_width(cr, glyph.stroke);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    const double lo = 0.5 - (glyph.size / 2.0);
    const double hi = 0.5 + (glyph.size / 2.0);
    switch (button) {
    case TitleBarButton::Close:
      cairo_move_to(cr, lo, lo);
      cairo_line_to(cr, hi, hi);
      cairo_move_to(cr, hi, lo);
      cairo_line_to(cr, lo, hi);
      break;
    case TitleBarButton::Maximize:
      cairo_rectangle(cr, lo, lo, glyph.size, glyph.size);
      break;
    case TitleBarButton::Minimize: {
      // An underscore sits low in the symbol's square, as a text underscore does.
      const double y = 0.5 + (glyph.size * 0.4);
      cairo_move_to(cr, lo, y);
      cairo_line_to(cr, hi, y);
      break;
    }
    }
    cairo_stroke(cr);
    cairo_destroy(cr);
    return createCairoBuffer(surface);
  }

  std::array<float, 4> titleBarButtonFill(
      std::array<float, 4> base, const std::array<float, 4>& bar, bool hovered, bool pressed, bool enabled
  ) {
    const float contrast = bar[0] * 0.2126F + bar[1] * 0.7152F + bar[2] * 0.0722F < 0.5F ? 1.0F : 0.0F;
    if (enabled && hovered) {
      for (size_t i = 0; i < 3; ++i) {
        base[i] += (contrast - base[i]) * 0.2F;
      }
    }
    if (enabled && pressed) {
      for (size_t i = 0; i < 3; ++i) {
        base[i] *= 0.8F;
      }
    }
    base[3] *= !enabled ? 0.35F : (hovered ? 1.0F : 0.85F);
    return base;
  }
} // namespace umbriel
