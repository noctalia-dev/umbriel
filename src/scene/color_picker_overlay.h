#pragma once
#include "scene/capture_overlay.h"

#include <cstdint>
#include <optional>
namespace umbriel {
  struct CaptureOutput;

  class ColorPickerOverlay {
  public:
    // The picked pixel of an output's frozen picture, drawn `cell` logical pixels wide.
    struct Sample {
      int x = 0;
      int y = 0;
      int cell = 1;
      // Empty when the pixel could not be read.
      std::optional<uint32_t> rgb;
    };

    bool create(CaptureOverlay& overlay);
    void magnify(CaptureOverlay& overlay, const CaptureOutput& output, const Sample& sample);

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
