#include "overview/preview_hits.h"

#include "config/config.h"
#include "overview/card.h"
#include "overview/output_presentation.h"
#include "overview/preview_nodes.h"
#include "overview/spread.h"
#include "overview/stage.h"
#include "overview/zoom.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <ranges>

namespace umbriel {

  namespace {
    // Topmost first: later outputs and later cards paint over earlier ones. Hit testing uses the same output clip as
    // rendering; a spread card carries its own.
    template <typename Match>
    OverviewCard* topmostCard(const OverviewStage& stage, double lx, double ly, Match&& match) {
      for (const auto& output : std::views::reverse(stage.outputs())) {
        const auto metrics = output->metrics(stage.zoom().scale());
        if (!metrics) {
          continue;
        }
        const bool onOutput = stage.spread() != nullptr || boxContains(metrics->outputBox, lx, ly);
        for (const auto& card : std::views::reverse(output->cards())) {
          if (match(*card, onOutput)) {
            return card.get();
          }
        }
      }
      return nullptr;
    }

    wlr_fbox
    reachBox(const PreviewMetrics& metrics, wlr_fbox box, const Workspace& workspace, size_t rowCount, RowReach reach) {
      const wlr_box& output = metrics.outputBox;
      const bool horizontal = metrics.horizontal();
      if (reach == RowReach::FloatingDrop || (reach != RowReach::Preview && workspace.scrollingLayout() != nullptr)) {
        if (horizontal) {
          box.y = output.y;
          box.height = output.height;
        } else {
          box.x = output.x;
          box.width = output.width;
        }
      }
      if (reach != RowReach::TiledDrop && reach != RowReach::FloatingDrop) {
        return box;
      }
      if (workspace.index() == 0) {
        if (horizontal) {
          box.width += box.x - output.x;
          box.x = output.x;
        } else {
          box.height += box.y - output.y;
          box.y = output.y;
        }
      }
      if (workspace.index() + 1 == rowCount) {
        if (horizontal) {
          box.width = output.x + output.width - box.x;
        } else {
          box.height = output.y + output.height - box.y;
        }
      }
      return box;
    }

    wlr_box gapHint(const wlr_box& visible, bool horizontal) {
      if (horizontal) {
        const int width = std::clamp(visible.width / 3, 4, 18);
        return {
            .x = visible.x + (visible.width - width) / 2,
            .y = visible.y,
            .width = width,
            .height = visible.height,
        };
      }
      const int height = std::clamp(visible.height / 3, 4, 18);
      return {
          .x = visible.x,
          .y = visible.y + (visible.height - height) / 2,
          .width = visible.width,
          .height = height,
      };
    }
  } // namespace

  OverviewCard* cardAt(const OverviewStage& stage, double lx, double ly) {
    const Spread* spread = stage.spread();
    return topmostCard(stage, lx, ly, [&](const OverviewCard& card, bool onOutput) {
      // A held card is reparented to the unclipped root and hits everywhere.
      return (onOutput || card.held()) && (spread == nullptr || spread->includes(card)) && card.contains(lx, ly);
    });
  }

  OverviewCard* closeButtonAt(const OverviewStage& stage, double lx, double ly) {
    return topmostCard(stage, lx, ly, [&](const OverviewCard& card, bool onOutput) {
      return onOutput && card.closesAt(lx, ly);
    });
  }

  View* previewTabAt(const OverviewStage& stage, double lx, double ly) {
    const auto hit = rowAt(stage, lx, ly, RowReach::Preview);
    const auto metrics = hit ? hit->output->metrics(stage.zoom().scale()) : std::nullopt;
    if (!metrics) {
      return nullptr;
    }
    const wlr_fbox preview = metrics->presentationBox(hit->output->scroll().current(), hit->row);
    const std::optional<TabHit> tab = hit->workspace->tabs().tabAt(
        metrics->outputBox.x + (lx - preview.x) / metrics->zoom, metrics->outputBox.y + (ly - preview.y) / metrics->zoom
    );
    return tab ? tab->tab : nullptr;
  }

  std::optional<RowHit> rowAt(const OverviewStage& stage, double lx, double ly, RowReach reach) {
    for (const auto& output : stage.outputs()) {
      const auto metrics = output->metrics(stage.zoom().scale());
      const WorkspaceGroup* group = output->group();
      // A preview can only own points on its own output, so a preview overhanging a neighbour never steals its targets.
      if (!metrics || group == nullptr || !boxContains(metrics->outputBox, lx, ly)) {
        continue;
      }
      for (size_t row = 0; row < output->rowCount(); ++row) {
        Workspace* workspace = group->workspaceAt(row);
        if (workspace == nullptr) {
          continue;
        }
        const wlr_fbox preview = metrics->presentationBox(output->scroll().current(), row);
        if (boxContains(reachBox(*metrics, preview, *workspace, output->rowCount(), reach), lx, ly)) {
          return RowHit{.output = output.get(), .row = row, .workspace = workspace};
        }
      }
    }
    return std::nullopt;
  }

  std::optional<RowGapHit> rowGapAt(const OverviewStage& stage, double lx, double ly) {
    for (const auto& output : stage.outputs()) {
      const auto metrics = output->metrics(stage.zoom().scale());
      const WorkspaceGroup* group = output->group();
      if (!metrics || group == nullptr || !group->dynamic() || group->workspaceCount() >= kMaxWorkspaces) {
        continue;
      }
      const bool horizontal = metrics->horizontal();
      const double scroll = output->scroll().current();
      const size_t count = std::min(group->workspaceCount(), output->rowCount());
      for (size_t row = 0; row < count; ++row) {
        const wlr_box lower = metrics->previewBox(scroll, row);
        // Row zero has no preceding preview. Its insertion gap begins at the output edge, so dynamic workspaces can
        // also be inserted before the first preview.
        int before = 0;
        if (row == 0) {
          before = horizontal ? metrics->outputBox.x : metrics->outputBox.y;
        } else {
          const wlr_box upper = metrics->previewBox(scroll, row - 1);
          before = horizontal ? upper.x + upper.width : upper.y + upper.height;
        }
        const int after = horizontal ? lower.x : lower.y;
        if (after <= before) {
          continue;
        }
        const wlr_box gap = horizontal ? wlr_box{before, lower.y, after - before, lower.height}
                                       : wlr_box{lower.x, before, lower.width, after - before};
        wlr_box visible{};
        if (wlr_box_intersection(&visible, &gap, &metrics->outputBox) && boxContains(visible, lx, ly)) {
          return RowGapHit{.output = output.get(), .row = row, .hint = gapHint(visible, horizontal)};
        }
      }
    }
    return std::nullopt;
  }

} // namespace umbriel
