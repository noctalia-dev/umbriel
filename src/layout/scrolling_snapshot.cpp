#include "layout/scrolling_snapshot.h"

#include "layout/strip_geometry.h"
#include "layout/strip_scroll.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace umbriel {

  namespace {

    struct ScrollingSnapshot final : LayoutSnapshot {
      struct Row {
        LayoutMemberId member = 0;
        double heightWeight = 1.0;
        double rememberedExtent = 0.0;
      };

      struct SavedColumn {
        std::vector<Row> rows;
        double topGapWeight = 0.0;
        double bottomGapWeight = 0.0;
        double widthFraction = 0.5;
        double savedWidthFraction = 0.0;
        double viewportCenterFraction = 0.5;
        ColumnTabs tabs;
      };

      LayoutMode mode() const override { return LayoutMode::Scrolling; }
      size_t memberCount() const override { return members; }

      std::vector<SavedColumn> columns;
      size_t members = 0;
      double scroll = 0.0;
      bool centeredRest = false;
      int viewportPrimary = 0;
      bool exactViewportRestorable = false;
    };

    double centerFraction(const StripGeometry& strip, int index, double scroll) {
      return (strip.center(index) - scroll) / static_cast<double>(strip.viewport());
    }

  } // namespace

  LayoutCapture captureStrip(const StripGeometry& strip, const StripScroll& scroll) {
    auto snapshot = std::make_shared<ScrollingSnapshot>();
    LayoutCapture capture{.snapshot = snapshot, .members = {}};
    snapshot->columns.reserve(static_cast<size_t>(strip.count()));
    for (int index = 0; index < strip.count(); ++index) {
      const Column& column = strip.column(index);
      ScrollingSnapshot::SavedColumn saved{
          .rows = {},
          .topGapWeight = column.topGapWeight,
          .bottomGapWeight = column.bottomGapWeight,
          .widthFraction = column.widthFrac,
          .savedWidthFraction = column.savedWidthFrac,
          .viewportCenterFraction = strip.viewport() > 0 ? centerFraction(strip, index, scroll.offset()) : 0.5,
          .tabs = column.tabs,
      };
      saved.rows.reserve(column.views.size());
      for (size_t row = 0; row < column.views.size(); ++row) {
        const auto id = static_cast<LayoutMemberId>(capture.members.size());
        capture.members.push_back({.id = id, .view = column.views[row]});
        saved.rows.push_back({
            .member = id,
            .heightWeight = row < column.heightWeights.size() ? column.heightWeights[row] : 1.0,
            .rememberedExtent =
                row < column.rememberedScrollingExtents.size() ? column.rememberedScrollingExtents[row] : 0.0,
        });
      }
      snapshot->columns.push_back(std::move(saved));
    }
    snapshot->members = capture.members.size();
    snapshot->scroll = scroll.offset();
    snapshot->centeredRest = scroll.centeredRest();
    snapshot->viewportPrimary = strip.viewport();
    if (strip.viewport() > 0) {
      const auto maximum = static_cast<double>(strip.maxScroll());
      snapshot->exactViewportRestorable =
          scroll.centeredRest() || (scroll.offset() >= 0.0 && scroll.offset() <= maximum);
    }
    return capture;
  }

  std::optional<std::vector<Column>>
  StripRestore::rebuildColumns(const LayoutSnapshot& base, std::span<const LayoutMember> members, StripScroll& scroll) {
    reset();
    const auto* snapshot = dynamic_cast<const ScrollingSnapshot*>(&base);
    if (snapshot == nullptr) {
      return std::nullopt;
    }
    const std::optional<std::vector<View*>> resolved = resolveLayoutMembers(snapshot->memberCount(), members);
    if (!resolved) {
      return std::nullopt;
    }

    m_snapshot = &base;
    m_complete = members.size() == snapshot->memberCount();
    std::vector<Column> columns;
    double bestCenterDistance = 0.0;
    for (const ScrollingSnapshot::SavedColumn& saved : snapshot->columns) {
      Column column{
          .views = {},
          .heightWeights = {},
          .topGapWeight = saved.topGapWeight,
          .bottomGapWeight = saved.bottomGapWeight,
          .widthFrac = saved.widthFraction,
          .savedWidthFrac = saved.savedWidthFraction,
          .restBeforeFill = std::nullopt,
          .rememberedScrollingExtents = {},
          .tabs = saved.tabs,
      };
      for (const ScrollingSnapshot::Row& row : saved.rows) {
        View* view = (*resolved)[static_cast<size_t>(row.member)];
        if (view != nullptr) {
          column.views.push_back(view);
          column.heightWeights.push_back(row.heightWeight);
          column.rememberedScrollingExtents.push_back(row.rememberedExtent);
        } else {
          // A member that did not come back leaves its row the way a close does.
          column.tabs.rowErased(column.views.size());
        }
      }
      if (!column.views.empty()) {
        const double centerDistance = std::abs(saved.viewportCenterFraction - 0.5);
        if (m_anchor == nullptr || centerDistance < bestCenterDistance) {
          m_anchor = column.views.front();
          m_centerFraction = saved.viewportCenterFraction;
          bestCenterDistance = centerDistance;
        }
        columns.push_back(std::move(column));
      }
    }
    if (m_complete) {
      scroll.restore(snapshot->scroll, snapshot->centeredRest);
    } else {
      scroll.restore(0.0, false);
    }
    return columns;
  }

  void StripRestore::restoreViewport(
      const LayoutSnapshot& base, const StripGeometry& strip, StripScroll& scroll, bool geometryUnchanged
  ) {
    const auto* snapshot = dynamic_cast<const ScrollingSnapshot*>(&base);
    if (snapshot == nullptr || m_snapshot != &base) {
      return;
    }
    const auto lanesUnmoved = [&] {
      if (strip.count() != static_cast<int>(snapshot->columns.size())) {
        return false;
      }
      for (int index = 0; index < strip.count(); ++index) {
        const double saved = snapshot->columns[static_cast<size_t>(index)].viewportCenterFraction;
        if (std::abs(centerFraction(strip, index, snapshot->scroll) - saved) > 1e-9) {
          return false;
        }
      }
      return true;
    };
    const bool exact = geometryUnchanged
        && m_complete
        && snapshot->exactViewportRestorable
        && snapshot->viewportPrimary == strip.viewport()
        && lanesUnmoved();
    const int anchor = strip.holding(m_anchor);
    if (exact) {
      scroll.set(snapshot->scroll, snapshot->centeredRest);
    } else if (anchor < 0) {
      scroll.set(0.0);
    } else if (snapshot->centeredRest) {
      scroll.centerColumn(strip, anchor);
    } else {
      const double restored = strip.center(anchor) - m_centerFraction * static_cast<double>(strip.viewport());
      scroll.set(std::clamp(restored, 0.0, static_cast<double>(strip.maxScroll())));
    }
    reset();
  }

} // namespace umbriel
