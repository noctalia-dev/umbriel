#pragma once

#include "scene/color_picker_overlay.h"
#include "scene/dmabuf_readback.h"

#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_buffer;
struct wlr_renderer;

namespace umbriel {
  struct CaptureOutput;

  // Picks one native pixel of a frozen output. The pointer moves the sample and the arrow keys nudge it.
  class ColorPick {
  public:
    explicit ColorPick(wlr_renderer* renderer) : m_renderer(renderer) {}

    bool create(CaptureOverlay& overlay) { return m_magnifier.create(overlay); }
    // Samples under the pointer, which is on `output`, and redraws the magnifier.
    void follow(CaptureOverlay& overlay, const CaptureOutput& output, double x, double y);
    // Only once follow() has placed the sample. The next follow() draws it.
    void nudge(int dx, int dy);
    // Whether the scroll was enough to change the magnification.
    bool zoom(double delta);
    // Empty when the pixel could not be read.
    std::optional<uint32_t> color() const { return m_color; }

  private:
    std::optional<uint32_t> sample();

    wlr_renderer* m_renderer;
    ColorPickerOverlay m_magnifier;
    wlr_buffer* m_image = nullptr;
    int m_sampleX = 0, m_sampleY = 0;
    int m_pointerX = -1, m_pointerY = -1;
    CairoSurface m_tile{nullptr, cairo_surface_destroy};
    wlr_box m_tileBox{};
    std::optional<uint32_t> m_color;
    int m_zoom = 12;
    double m_scroll = 0;
  };
} // namespace umbriel
