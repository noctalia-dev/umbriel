#pragma once
#include "scene/capture_overlay.h"

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {
  struct RegionStyle {
    float borderWidth = 2.0F;
    float dimOpacity = 0.52F;
    bool showHint = true;
    bool showDimensions = true;
  };

  class RegionOverlay {
  public:
    struct Shortcuts {
      bool copy;
      bool save;
    };

    RegionStyle style;

    int handleReach() const;
    bool create(CaptureOverlay& overlay);
    struct Frame {
      wlr_box bounds{};    // everything the overlay covers
      wlr_box selection{}; // empty before the first press
      wlr_box output{};    // under the pointer; holds the hint
      double scale = 1.0;
      wlr_box labelOutput{}; // holds the dimensions
      double selectionScale = 1.0;
      bool confirm = false;
      // An output is picked instead of an area.
      bool pickOutput = false;
      Shortcuts shortcuts{};
    };
    void update(CaptureOverlay& overlay, const Frame& frame);
    // Above the selection, else below it, else inside it, always within the output.
    static wlr_box placeDimensions(
        const wlr_box& selection, const wlr_box& output, int width, int height, int gap, const wlr_box& avoid
    );

  private:
    int handleOffset() const;
    int handleRadius() const;
    std::array<wlr_scene_rect*, 4> m_shade{};
    std::array<wlr_scene_rect*, 4> m_edges{};
    std::array<wlr_scene_rect*, 8> m_handles{};
    CaptureOverlay::Label m_dimensions;
  };
} // namespace umbriel
