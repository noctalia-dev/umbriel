#pragma once
#include "scene/capture_overlay.h"

namespace umbriel {
  class RegionOverlay {
  public:
    struct Shortcuts {
      bool copy;
      bool save;
    };

    float borderWidth = 2.0F;
    float dimOpacity = 0.52F;
    bool showHint = true;
    bool showDimensions = true;
    bool showHandles = true;

    int handleReach() const;
    bool create(CaptureOverlay& overlay);
    void update(
        CaptureOverlay& overlay, const wlr_box& bounds, const wlr_box& selection, const wlr_box& output, double scale,
        bool confirm, const wlr_box& labelOutput, double selectionScale, bool pickOutput = false,
        Shortcuts shortcuts = {}
    );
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
