#include "overview/preview_metrics.h"

#include "overview/zoom.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

namespace umbriel {

  PreviewProjection PreviewMetrics::projection() const {
    return {
        .outputBox = outputBox,
        .zoom = zoom,
        .overviewZoom = OverviewZoom::settled(),
        .outputScale = outputScale,
        .outputPixelWidth = outputPixelWidth,
        .outputPixelHeight = outputPixelHeight,
        .horizontal = horizontal(),
    };
  }

  wlr_fbox PreviewMetrics::presentationBox(double scroll, size_t row) const {
    return project(
        {static_cast<double>(outputBox.x), static_cast<double>(outputBox.y), static_cast<double>(outputBox.width),
         static_cast<double>(outputBox.height)},
        scroll, row
    );
  }

  wlr_fbox PreviewMetrics::project(const wlr_fbox& world, double scroll, size_t row) const {
    return projectPreviewPresentationBox(projection(), world, scroll, row);
  }

  double PreviewMetrics::rowStep() const {
    return previewGrid(outputBox.width, outputBox.height, zoom, horizontal()).step(horizontal());
  }

  std::optional<PreviewMetrics>
  previewMetrics(const DesktopOutput& output, const DesktopOutputs& outputs, const WorkspaceGroup* group, double zoom) {
    PreviewMetrics metrics;
    wlr_output_layout_get_box(outputs.layout(), output.wlr(), &metrics.outputBox);
    if (metrics.outputBox.width <= 0 || metrics.outputBox.height <= 0) {
      return std::nullopt;
    }
    metrics.usableBox = output.usableArea();
    if (metrics.usableBox.width <= 0 || metrics.usableBox.height <= 0) {
      metrics.usableBox = metrics.outputBox;
    }
    metrics.zoom = zoom;
    metrics.outputScale = output.wlr()->scale;
    wlr_output_transformed_resolution(output.wlr(), &metrics.outputPixelWidth, &metrics.outputPixelHeight);
    metrics.axis = group != nullptr ? group->workspaceAxis() : WorkspaceAxis::Vertical;
    return metrics;
  }

} // namespace umbriel
