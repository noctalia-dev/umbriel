#pragma once

#include <algorithm>
#include <cairo.h>
#include <cstdint>
#include <cstring>

// A fixed, pre-rendered document: scrolling only copies a different viewport.
// This isolates compositor damage/texture work from layout, network and timers.
class BenchmarkDocument {
public:
  ~BenchmarkDocument() {
    if (m_image != nullptr) {
      cairo_surface_destroy(m_image);
    }
  }
  void paint(void* pixels, int width, int height, unsigned offset) {
    constexpr int documentHeight = 4096;
    if (m_image == nullptr || cairo_image_surface_get_width(m_image) != width) {
      if (m_image != nullptr) {
        cairo_surface_destroy(m_image);
      }
      m_image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, documentHeight);
      cairo_t* cr = cairo_create(m_image);
      cairo_set_source_rgb(cr, .94, .95, .97);
      cairo_paint(cr);
      cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
      for (int y = 20, row = 0; y < documentHeight; y += 240, ++row) {
        cairo_set_source_rgb(cr, .12, .18, .26);
        cairo_set_font_size(cr, 24);
        cairo_move_to(cr, 24, y + 28);
        cairo_show_text(cr, "A document behind the glass");
        cairo_set_font_size(cr, 14);
        for (int line = 0; line < 4; ++line) {
          cairo_move_to(cr, 24, y + 60 + line * 22);
          cairo_show_text(cr, "Scrolling text, fine details and broad colour boundaries.");
        }
        for (int card = 0; card < 4; ++card) {
          cairo_pattern_t* gradient = cairo_pattern_create_linear(0, y + 150, width, y + 215);
          cairo_pattern_add_color_stop_rgb(gradient, 0, .1 + .12 * (row % 4), .3 + .1 * card, .7);
          cairo_pattern_add_color_stop_rgb(gradient, 1, .8, .25 + .1 * card, .25);
          cairo_set_source(cr, gradient);
          cairo_rectangle(cr, 24 + card * (width - 48) / 4, y + 150, (width - 64) / 4, 65);
          cairo_fill(cr);
          cairo_pattern_destroy(gradient);
        }
      }
      cairo_destroy(cr);
      cairo_surface_flush(m_image);
    }
    const auto* source = cairo_image_surface_get_data(m_image);
    const int stride = cairo_image_surface_get_stride(m_image);
    auto* destination = static_cast<uint8_t*>(pixels);
    for (int y = 0; y < height; ++y) {
      std::memcpy(
          destination + static_cast<size_t>(y) * width * 4, source + ((y + offset) % documentHeight) * stride,
          static_cast<size_t>(width) * 4
      );
    }
  }

private:
  cairo_surface_t* m_image = nullptr;
};
