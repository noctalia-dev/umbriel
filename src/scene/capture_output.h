#pragma once

#include <algorithm>
#include <ranges>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_buffer;

namespace umbriel {
  // One output on the desktop being captured.
  struct CaptureOutput {
    wlr_box box{};
    double scale = 1.0;
    // The frozen picture, null while the desktop stays live.
    wlr_buffer* image = nullptr;
  };

  // The highest scale among the outputs an area touches, also when it spans outputs with different scales or negative
  // origins. 0 when it touches none.
  template <std::ranges::input_range Outputs> double captureScale(const Outputs& outputs, const wlr_box& area) {
    double scale = 0;
    for (const auto& output : outputs) {
      wlr_box hit{};
      if (wlr_box_intersection(&hit, &area, &output.box)) {
        scale = std::max(scale, output.scale);
      }
    }
    return scale;
  }
} // namespace umbriel
