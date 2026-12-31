#include "overview/output_presentation.h"

#include "config/config.h"
#include "core/easing.h"
#include "overview/card.h"
#include "overview/preview_nodes.h"
#include "overview/workspace_background.h"
#include "overview/zoom.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/scene_roots.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <ranges>
#include <tuple>
#include <utility>

namespace umbriel {

  OutputPresentation::OutputPresentation(
      const PreviewContext& context, const LayerSurfaces& layers, const WorkspaceInventory& workspaces,
      DesktopOutput& output, bool mirrorBottomLayer, std::function<void(OutputPresentation&)> desktopCommitted
  )
      : m_context(context), m_workspaces(workspaces), m_output(output),
        m_tree(wlr_scene_tree_create(context.scene.roots.tree(SceneRoot::Overview))),
        m_desktop(
            output, layers, context.surfaces.colors, mirrorBottomLayer,
            [this, committed = std::move(desktopCommitted)] { committed(*this); }
        ) {
    if (m_tree == nullptr) {
      return;
    }
    const auto& blur = config().appearance.blur;
    if (config().overview.backgroundBlur && blur.enabled) {
      m_blur = wlr_scene_blur_create(context.scene.roots.tree(SceneRoot::OverviewBlur), 1, 1);
      if (m_blur != nullptr) {
        wlr_scene_blur_set_should_only_blur_bottom_layer(m_blur, blur.optimized);
      }
    }
    const float clear[4] = {};
    m_tint = wlr_scene_rect_create(m_tree, 1, 1, clear);
    wlr_scene_rect_set_corner_radius(m_tint, 0);
    m_rowTree = wlr_scene_tree_create(m_tree);
    m_tileShadows = wlr_scene_tree_create(m_tree);
    if (const Workspace* active = group()->active()) {
      m_activeRow = active->index();
    }
    m_scroll.snap(static_cast<double>(m_activeRow));
    syncRows();
  }

  OutputPresentation::~OutputPresentation() {
    m_cards.clear();
    m_rows.clear();
    if (m_blur != nullptr) {
      wlr_scene_node_destroy(&m_blur->node);
    }
    if (m_tree == nullptr) {
      return;
    }
    // A snapshot already reaped is skipped by id.
    for (const CloseSnapshotId id : m_closeSnapshots) {
      if (CloseSnapshot* snapshot = m_context.scene.closeSnapshots.find(id)) {
        snapshot->reparent(m_context.scene.roots.tree(SceneRoot::Overview));
      }
    }
    wlr_scene_node_destroy(&m_tree->node);
  }

  WorkspaceGroup* OutputPresentation::group() const { return m_workspaces.groupOn(&m_output); }

  std::optional<PreviewMetrics> OutputPresentation::metrics(double zoom) const {
    return previewMetrics(m_output, m_context.scene.outputs, group(), zoom);
  }

  wlr_scene_node* OutputPresentation::backdropNode() const { return &m_tint->node; }

  void OutputPresentation::scheduleFrame() const { wlr_output_schedule_frame(m_output.wlr()); }

  // -: cards

  void OutputPresentation::add(std::unique_ptr<OverviewCard> card) {
    card->setOwner(*this);
    m_cards.push_back(std::move(card));
  }

  std::unique_ptr<OverviewCard> OutputPresentation::take(const OverviewCard& card) {
    const auto it = std::ranges::find_if(m_cards, [&card](const auto& candidate) { return candidate.get() == &card; });
    if (it == m_cards.end()) {
      return nullptr;
    }
    std::unique_ptr<OverviewCard> taken = std::move(*it);
    m_cards.erase(it);
    return taken;
  }

  void OutputPresentation::restack(const wlr_scene_tree* parent, const View* liveTarget, bool spread) {
    // Cards stack by (row, floating or fullscreen, focused tile, stacking rank) in both the scene and the hit-testing
    // order, so focused tiled cards keep their borders intact over adjacent tiles.
    const WorkspaceGroup* group = this->group();
    if (group == nullptr) {
      return;
    }
    std::vector<View*> order;
    for (size_t row = 0; row < group->workspaceCount(); ++row) {
      if (const Workspace* workspace = group->workspaceAt(row); workspace != nullptr) {
        std::ranges::copy(drawOrder(workspace->allViews()), std::back_inserter(order));
      }
    }
    const auto rank = [&order, liveTarget, spread](const std::unique_ptr<OverviewCard>& card) {
      const View& view = card->view();
      const ptrdiff_t stackingRank = std::ranges::find(order, &view) - order.begin();
      const Workspace* workspace = view.workspace();
      const size_t row = workspace != nullptr ? workspace->index() : std::numeric_limits<size_t>::max();
      const bool aboveTiles = !view.placement().tiled() || view.role().currentFullscreen();
      const bool focusedInRow = workspace != nullptr && workspace->focusedView() == &view;
      const bool focusedTile =
          !aboveTiles && (spread ? &view == liveTarget : !card->held() && (&view == liveTarget || focusedInRow));
      return std::tuple{row, aboveTiles, focusedTile, stackingRank};
    };
    if (std::ranges::is_sorted(m_cards, {}, rank)) {
      return;
    }
    // A dragged card sits in the overview root. The others restack upward from the lowest one's slot, so nodes kept
    // below the cards stay below them.
    const auto stacked = [parent](const std::unique_ptr<OverviewCard>& card) { return card->node()->parent == parent; };
    const auto lowest = std::ranges::find_if(m_cards, stacked);
    if (lowest == m_cards.end()) {
      return;
    }
    wlr_scene_node* anchor = (*lowest)->node();
    std::ranges::stable_sort(m_cards, {}, rank);
    wlr_scene_node* previous = nullptr;
    for (const auto& card : m_cards | std::views::filter(stacked)) {
      wlr_scene_node* node = card->node();
      if (previous != nullptr) {
        wlr_scene_node_place_above(node, previous);
      } else if (node != anchor) {
        wlr_scene_node_place_below(node, anchor);
      }
      previous = node;
    }
    // Miniatures stack the same way; their tree holds nothing else.
    for (const auto& card : m_cards) {
      if (CardMiniature* miniature = card->miniature()) {
        miniature->raise();
      }
    }
  }

  void OutputPresentation::keepSnapshot(CloseSnapshotId id) {
    std::erase_if(m_closeSnapshots, [this](CloseSnapshotId held) {
      return m_context.scene.closeSnapshots.find(held) == nullptr;
    });
    m_closeSnapshots.push_back(id);
  }

  // -: rows

  void OutputPresentation::syncRows() {
    const WorkspaceGroup* group = this->group();
    if (group == nullptr) {
      return;
    }
    // Renumbering rows on one side of the active workspace must shift the filmstrip scroll by the same amount,
    // otherwise every surviving card visibly jumps even though its workspace identity did not move.
    if (const Workspace* active = group->active()) {
      m_scroll.translate(static_cast<double>(active->index()) - static_cast<double>(m_activeRow));
      m_activeRow = active->index();
    }
    while (m_rows.size() > group->workspaceCount()) {
      m_rows.pop_back();
    }
    while (m_rows.size() < group->workspaceCount()) {
      auto background = std::make_unique<WorkspaceBackground>(m_rowTree, m_desktop);
      if (background->tree() != nullptr) {
        // The first row covers the ones after it.
        wlr_scene_node_lower_to_bottom(&background->tree()->node);
      }
      m_rows.push_back(std::move(background));
    }
    for (const auto& card : m_cards) {
      if (const Workspace* workspace = card->view().workspace()) {
        card->setRow(workspace->index());
      }
    }
  }

  bool OutputPresentation::animateTo(double row, double velocity, uint64_t nowMsec) {
    const auto& animation = config().animation;
    const auto& overview = animation.overview;
    if (!animation.enabled || !overview.enabled) {
      m_scroll.snap(row);
      return false;
    }
    if (overview.workspaceCurve.easing == Easing::Spring) {
      m_scroll.settleSpring(row, overview.workspaceCurve.spring, velocity);
    } else {
      m_scroll.retarget(row, overview.durationMs, overview.workspaceCurve);
    }
    m_scroll.seedStartMsec(static_cast<double>(nowMsec));
    return true;
  }

  bool OutputPresentation::tickScroll(double nowMsec, const OverviewZoom& zoom) {
    if (!m_scroll.tick(nowMsec)) {
      return false;
    }
    if (m_scroll.animating() && m_scroll.curve().easing == Easing::Spring) {
      if (const auto metrics = this->metrics(zoom.scale())) {
        finishScrollSpringTail(*metrics, zoom.motion().animating());
      }
    }
    return true;
  }

  void OutputPresentation::finishScrollSpringTail(const PreviewMetrics& metrics, bool zoomAnimating) {
    const PreviewProjection projection = metrics.projection();
    const wlr_box& output = metrics.outputBox;
    const wlr_fbox background{
        static_cast<double>(output.x),
        static_cast<double>(output.y),
        static_cast<double>(output.width),
        static_cast<double>(output.height),
    };

    // Row spacing has a different rounding phase from the centered previews and cards. Check their edges across the
    // spring's entire remaining excursion.
    const auto edgesSettled = [&](double target, double remaining) {
      for (size_t row = 0; row < m_rows.size(); ++row) {
        if (!previewRowEdgesSettled(projection, background, row, target, remaining)) {
          return false;
        }
      }
      return std::ranges::all_of(m_cards, [&](const auto& card) {
        return card->held()
            || !card->shown()
            || previewRowEdgesSettled(projection, card->view().motion().presentedBox(), card->row(), target, remaining);
      });
    };
    static_cast<void>(finishPreviewRowScrollSpringTail(m_scroll, projection, zoomAnimating, edgesSettled));
  }

  // -: layout

  void OutputPresentation::layoutBackdrop(const PreviewMetrics& metrics, const OverviewZoom& zoom) {
    const wlr_box& box = metrics.outputBox;
    // Previews overhang the output by design (adjacent workspaces peek in). One clip on this output's overview tree
    // contains every card, ring, and workspace background, so none needs to trim its own geometry. The dragged card is
    // reparented out to the unclipped overview root, which is what lets it span outputs.
    wlr_scene_tree_set_clip(m_tree, &box);
    if (m_blur != nullptr) {
      wlr_scene_node_set_enabled(&m_blur->node, zoom.progress() > 0.001);
      wlr_scene_node_set_position(&m_blur->node, box.x, box.y);
      if (m_blur->width != box.width || m_blur->height != box.height) {
        wlr_scene_blur_set_size(m_blur, box.width, box.height);
      }
      const auto level = static_cast<float>(zoom.level());
      if (m_blur->alpha != level) {
        wlr_scene_blur_set_alpha(m_blur, level);
      }
      if (m_blur->strength != level) {
        wlr_scene_blur_set_strength(m_blur, level);
      }
    }

    wlr_scene_node_set_position(&m_tint->node, box.x, box.y);
    wlr_scene_rect_set_size(m_tint, box.width, box.height);
    const std::array<float, 4> tint = premultipliedTint(config().colors.overview.backgroundTint, zoom.progress());
    // A fully transparent tint leaves the wallpaper untouched.
    wlr_scene_node_set_enabled(&m_tint->node, tint[3] > 0.001F);
    wlr_scene_rect_set_color(m_tint, tint.data());
    m_desktop.refresh();
  }

  void OutputPresentation::layoutRows(const PreviewMetrics& metrics, double level) {
    for (size_t row = 0; row < m_rows.size(); ++row) {
      m_rows[row]->layout(
          metrics,
          {.box = metrics.presentationBox(m_scroll.current(), row),
           .radius = WorkspaceBackground::radiusAt(level),
           .level = level}
      );
    }
  }

  void OutputPresentation::layoutInset(const PreviewMetrics& metrics, const wlr_fbox& inset, double level) {
    for (size_t row = 0; row < m_rows.size(); ++row) {
      if (row != m_activeRow) {
        m_rows[row]->hide();
        continue;
      }
      // The grid covers the widgets, so they fade out with the opening instead of cluttering the cards.
      m_rows[row]->layout(
          metrics,
          {.box = inset,
           .radius = WorkspaceBackground::radiusAt(level),
           .level = level,
           .cover = true,
           .bottomLayerOpacity = static_cast<float>(1.0 - level)}
      );
    }
  }

} // namespace umbriel
