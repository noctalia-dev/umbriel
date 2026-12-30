#pragma once

#include "config/workspaces.h"
#include "overview/preview_geometry.h"

#include <cstddef>
#include <optional>

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class WorkspaceGroup;

  // Workspace preview placement for one output at one zoom. Previews step along the output's workspace axis; the other
  // axis stays centered.
  struct PreviewMetrics {
    wlr_box outputBox{};
    // Output box minus the layer-shell exclusive zones. Panels of the top and overlay layers draw over the overview, so
    // on-output is not the same as on-screen for anything the overview wants readable.
    wlr_box usableBox{};
    double zoom = 1.0;
    double outputScale = 1.0;
    int outputPixelWidth = 0;
    int outputPixelHeight = 0;
    WorkspaceAxis axis = WorkspaceAxis::Vertical;

    bool horizontal() const { return axis == WorkspaceAxis::Horizontal; }
    PreviewProjection projection() const;
    // The workspace preview's box in layout coordinates, with the filmstrip at row `scroll`.
    wlr_fbox presentationBox(double scroll, size_t row) const;
    wlr_box previewBox(double scroll, size_t row) const { return roundedPreviewBox(presentationBox(scroll, row)); }
    // Where `world`, a box on the desktop of the workspace at `row`, shows in its preview.
    wlr_fbox project(const wlr_fbox& world, double scroll, size_t row) const;
    // Distance between neighbouring previews.
    double rowStep() const;
  };

  // Empty when the output has no place in the layout.
  std::optional<PreviewMetrics>
  previewMetrics(const DesktopOutput& output, const DesktopOutputs& outputs, const WorkspaceGroup* group, double zoom);

} // namespace umbriel
