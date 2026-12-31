#pragma once

#include "core/animated_value.h"
#include "core/close_snapshot_id.h"
#include "overview/desktop_mirrors.h"
#include "overview/preview_context.h"
#include "overview/preview_metrics.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct wlr_scene_blur;
struct wlr_scene_node;
struct wlr_scene_rect;

namespace umbriel {

  class OverviewCard;
  class OverviewZoom;
  class View;
  class WorkspaceBackground;
  class WorkspaceGroup;
  class WorkspaceInventory;

  // The overview on one output: its backdrop, one background per workspace row, the cards of its workspaces, and how
  // far the filmstrip is scrolled.
  class OutputPresentation {
  public:
    // `mirrorBottomLayer` copies the bottom layer into the previews, for when the real one is hidden.
    // `desktopCommitted` runs when a wallpaper or panel copied into the previews committed.
    OutputPresentation(
        const PreviewContext& context, const LayerSurfaces& layers, const WorkspaceInventory& workspaces,
        DesktopOutput& output, bool mirrorBottomLayer, std::function<void(OutputPresentation&)> desktopCommitted
    );
    // Moves close snapshots still fading here to the overview root, for their owner to reap.
    ~OutputPresentation();
    OutputPresentation(const OutputPresentation&) = delete;
    OutputPresentation& operator=(const OutputPresentation&) = delete;

    DesktopOutput& output() const { return m_output; }
    // Null when the scene could not allocate the presentation.
    wlr_scene_tree* tree() const { return m_tree; }
    WorkspaceGroup* group() const;
    std::optional<PreviewMetrics> metrics(double zoom) const;
    DesktopMirrors& desktop() { return m_desktop; }
    // Above the backdrop and below every workspace background.
    wlr_scene_node* backdropNode() const;
    // Card shadows the real scene draws below every tile: above the workspace backgrounds, below every card.
    wlr_scene_tree* tileShadows() const { return m_tileShadows; }
    void scheduleFrame() const;

    std::span<const std::unique_ptr<OverviewCard>> cards() const { return m_cards; }
    void add(std::unique_ptr<OverviewCard> card);
    std::unique_ptr<OverviewCard> take(const OverviewCard& card);
    // Orders the cards, in the scene under `parent` and for hit tests, as the workspaces stack their windows. In the
    // filmstrip each workspace's focused tile comes up over its neighbours, in the spread only `liveTarget` does.
    void restack(const wlr_scene_tree* parent, const View* liveTarget, bool spread);

    // Filmstrip position in workspace rows: 1.5 sits halfway between rows 1 and 2. Wheel steps, keyboard moves and
    // touchpad releases all animate this one value; a gesture in flight snaps it to follow the fingers.
    const AnimatedValue& scroll() const { return m_scroll; }
    void scrollTo(double row) { m_scroll.snap(row); }
    // Starts at `velocity` in rows per second. Returns false when animations are off and the row was taken at once.
    bool animateTo(double row, double velocity, uint64_t nowMsec);
    // Returns whether the scroll moved. A zoom in flight owns the preview edges, so its spring keeps running then.
    bool tickScroll(double nowMsec, const OverviewZoom& zoom);

    size_t rowCount() const { return m_rows.size(); }
    size_t activeRow() const { return m_activeRow; }
    void setActiveRow(size_t row) { m_activeRow = row; }
    // Follows workspaces added, removed or renumbered. The filmstrip keeps showing what it shows.
    void syncRows();

    // The backdrop, and the wallpaper copies the backgrounds show.
    void layoutBackdrop(const PreviewMetrics& metrics, const OverviewZoom& zoom);
    void layoutRows(const PreviewMetrics& metrics, double level);
    // Shows only the active workspace's background, covering `inset`.
    void layoutInset(const PreviewMetrics& metrics, const wlr_fbox& inset, double level);

    // Takes a close snapshot fading under this output's tree.
    void keepSnapshot(CloseSnapshotId id);

  private:
    void finishScrollSpringTail(const PreviewMetrics& metrics, bool zoomAnimating);

    const PreviewContext& m_context;
    const WorkspaceInventory& m_workspaces;
    DesktopOutput& m_output;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_blur* m_blur = nullptr;
    wlr_scene_rect* m_tint = nullptr;
    wlr_scene_tree* m_rowTree = nullptr;
    wlr_scene_tree* m_tileShadows = nullptr;
    DesktopMirrors m_desktop;
    std::vector<std::unique_ptr<WorkspaceBackground>> m_rows;
    std::vector<std::unique_ptr<OverviewCard>> m_cards;
    AnimatedValue m_scroll;
    size_t m_activeRow = 0;
    std::vector<CloseSnapshotId> m_closeSnapshots;
  };

} // namespace umbriel
