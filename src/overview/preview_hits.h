#pragma once

#include "overview/preview_metrics.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class OutputPresentation;
  class OverviewCard;
  class OverviewStage;
  class View;
  class Workspace;

  // The topmost card, or card with a visible close button, under a point.
  OverviewCard* cardAt(const OverviewStage& stage, double lx, double ly);
  OverviewCard* closeButtonAt(const OverviewStage& stage, double lx, double ly);
  // The tab under a point on a preview's tab bar.
  View* previewTabAt(const OverviewStage& stage, double lx, double ly);

  // How far the area that hits a workspace row reaches past its centered preview.
  enum class RowReach : uint8_t {
    Preview,
    // Scrolling strips overhang the preview, so their rows span the output along the scrolling axis.
    Strip,
    // For a dragged tile: Strip, and the rows at either end of the filmstrip claim the space out to the output edge, so
    // a card dragged (or edge-scroll panned) past the last preview still drops on the end workspace. Insertion gaps
    // keep priority over it.
    TiledDrop,
    // For a dragged floating window, which can overhang the preview of any layout.
    FloatingDrop,
  };
  struct RowHit {
    OutputPresentation* output = nullptr;
    size_t row = 0;
    Workspace* workspace = nullptr;
  };
  std::optional<RowHit> rowAt(const OverviewStage& stage, double lx, double ly, RowReach reach);

  // A gap between previews, where a drop opens a workspace.
  struct RowGapHit {
    OutputPresentation* output = nullptr;
    // The new workspace's row.
    size_t row = 0;
    // A bar across the gap: thin along the workspace axis, preview-sized across it.
    wlr_box hint{};
  };
  std::optional<RowGapHit> rowGapAt(const OverviewStage& stage, double lx, double ly);

} // namespace umbriel
