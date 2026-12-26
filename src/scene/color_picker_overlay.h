#pragma once
#include "scene/capture_overlay.h"

#include <cstdint>
#include <optional>
namespace umbriel {
  class ColorPickerOverlay {
  public:
    bool create(CaptureOverlay& overlay);
    void magnify(
        CaptureOverlay& overlay, wlr_buffer* image, const wlr_box& output, double scale, int x, int y, int cell,
        std::optional<uint32_t> rgb
    );

  private:
    wlr_scene_rect* m_rim = nullptr;
    std::array<wlr_scene_rect*, 4> m_reticle{};
    // At 12x and above the loupe shows at most thirteen rows and columns.
    std::array<wlr_scene_rect*, 24> m_grid{};
    wlr_scene_buffer* m_readout = nullptr;
    wlr_scene_buffer* m_zoom = nullptr;

    std::optional<uint32_t> m_rgb;
    int m_density = 0;
  };
} // namespace umbriel
