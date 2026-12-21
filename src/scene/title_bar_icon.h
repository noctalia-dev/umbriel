#pragma once

#include "scene/ssd_frame_geometry.h"

#include <array>

struct wlr_buffer;

namespace umbriel {
  // A symbol's side and stroke width, each a fraction of the button it is drawn on.
  struct TitleBarGlyph {
    double size = 0.5;
    double stroke = 1.0 / 12.0;
    bool operator==(const TitleBarGlyph&) const = default;
  };

  // The glyph for a `button` logical pixels wide; a negative setting derives that dimension from the button.
  TitleBarGlyph titleBarGlyph(int button, int size, double stroke);

  // Rasterizes geometric button strokes into a transparent square at the requested device resolution.
  [[nodiscard]] wlr_buffer*
  renderTitleBarIcon(TitleBarButton button, int pixels, const std::array<float, 4>& color, const TitleBarGlyph& glyph);

  // Copies borrowed ARGB/XRGB pixels into a square buffer, preserving the source aspect ratio.
  [[nodiscard]] wlr_buffer*
  renderAppIcon(void* data, int width, int height, size_t stride, uint32_t format, int pixels);

  // A title-bar button's straight-alpha fill over a bar of color `bar`: lightened toward the bar's contrast while
  // hovered, darkened while pressed, and faded when idle or disabled.
  std::array<float, 4> titleBarButtonFill(
      std::array<float, 4> base, const std::array<float, 4>& bar, bool hovered, bool pressed, bool enabled = true
  );
} // namespace umbriel
