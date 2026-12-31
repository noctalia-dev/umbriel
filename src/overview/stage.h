#pragma once

#include "overview/preview_context.h"
#include "overview/shortcut_badges.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct wlr_scene_tree;

namespace umbriel {

  class DesktopOutput;
  class LayerSurfaces;
  class OutputPresentation;
  class OverviewCard;
  class OverviewZoom;
  class Spread;
  class View;
  class ViewRegistry;
  class Workspace;
  class WorkspaceInventory;
  struct OverviewHooks;
  struct CardPose;
  struct PreviewMetrics;

  // What the open overview shows: a presentation per output with a card per window, arranged as filmstrips of
  // workspaces or as the window spread. Lays all of it out for the current zoom, and keeps the cards in step with the
  // windows. Clients are never reconfigured: the real window trees are hidden while it is built.
  class OverviewStage {
  public:
    OverviewStage(
        const PreviewContext& context, const ViewRegistry& views, const LayerSurfaces& layers,
        const WorkspaceInventory& workspaces, const OverviewZoom& zoom, const OverviewHooks& hooks
    );
    ~OverviewStage();
    OverviewStage(const OverviewStage&) = delete;
    OverviewStage& operator=(const OverviewStage&) = delete;

    // Presents every output that has workspaces, as the window spread when `spread` is given. False when none has.
    // `mirrorBottomLayer` copies the bottom layer into the previews, for when the real one is hidden.
    [[nodiscard]] bool build(std::unique_ptr<Spread> spread, bool mirrorBottomLayer);
    void clear();
    void remove(OutputPresentation& output);

    const SceneContext& scene() const { return m_context.scene; }
    const OverviewZoom& zoom() const { return m_zoom; }
    wlr_scene_tree* tree() const;
    std::span<const std::unique_ptr<OutputPresentation>> outputs() const { return m_outputs; }
    // Null for an output or workspace the overview does not present, and for null.
    OutputPresentation* on(const DesktopOutput* output) const;
    OutputPresentation* on(const Workspace* workspace) const;
    // Whether `workspace` still is a row, without dereferencing it: reconciling dynamic workspaces can prune a row that
    // drop or press state still names.
    bool holdsRow(const Workspace* workspace) const;
    // Null in the filmstrip.
    Spread* spread() const { return m_spread.get(); }
    ShortcutBadges& badges() { return m_badges; }

    // The active workspace on the output holding the cursor.
    Workspace* preferredWorkspace() const;
    // The window a focus or close action would act on right now: the spread's selection, or the focused view of the
    // preferred workspace. Null when that workspace is empty, which is also when those actions do nothing.
    View* liveTarget() const;

    OverviewCard* card(const View* view) const;
    // The output a card is drawn on: the invoking output for a gathered spread, otherwise its window's.
    DesktopOutput& drawnOn(const OverviewCard& card) const;
    // Adds a card for a window that gets one. The caller arranges the cards again.
    void addCard(View& view);
    void dropCard(const View& view);
    // Gives the window a new card at its current place in the stack.
    void rebuildCard(View& view);
    // Follows the window to its workspace's row and output.
    void moveCard(View& view);
    // Leaves a frozen copy of the card behind for the window's close animation.
    void snapshotCard(const View& view);

    // Windows or workspaces changed: labels the cards again, places them in the spread's grid again, and lays out. A
    // closing spread keeps its grid, so the cards return to the desktop from where they were.
    void rearrange();
    void layout();
    void layout(OutputPresentation& output);
    void restack();
    void restack(OutputPresentation& output);
    void scheduleFrames() const;
    // Refreshes every card's animation and persistent effect slots from its view.
    void syncEffects();
    void refreshIcons(const View* changed);
    // Physical pixels the fastest visible edge moves over the zoom's current travel, for ending a spring once its
    // remaining motion can no longer change a pixel.
    double zoomTravelPixels() const;

    // Moves an output's filmstrip onto `row`, starting at `velocity` rows per second when a touchpad gesture left that
    // speed. The spread has no filmstrip to move. False when it is there already.
    bool moveRows(OutputPresentation& output, double row, double velocity = 0);

    // The window whose close button the pointer is over, and the one it went down on.
    const View* hoveredClose() const { return m_hoveredClose; }
    View* pressedClose() const { return m_pressedClose; }
    void hoverClose(const View* view);
    void pressClose(View* view);

  private:
    OverviewCard* createCard(OutputPresentation& output, View& view, size_t row);
    void releaseCard(std::unique_ptr<OverviewCard> card);
    void cardCommitted(const View& view);
    void layoutCard(OverviewCard& card, const PreviewMetrics& metrics, const View* liveTarget);
    CardPose rowPose(const OverviewCard& card, const PreviewMetrics& metrics) const;
    std::array<float, 4> borderColor(const OverviewCard& card, const View* liveTarget) const;
    bool showsFocus(const OverviewCard& card, const View* liveTarget) const;
    void syncEffects(OverviewCard& card);
    // Applies `alpha` to every pinned window and full opacity to every other.
    void fadePinned(float alpha) const;
    wlr_scene_tree* cardTree(const OutputPresentation& output) const;

    PreviewContext m_context;
    const ViewRegistry& m_views;
    const LayerSurfaces& m_layers;
    const WorkspaceInventory& m_workspaces;
    const OverviewZoom& m_zoom;
    const OverviewHooks& m_hooks;
    ShortcutBadges m_badges;
    std::unique_ptr<Spread> m_spread;
    std::vector<std::unique_ptr<OutputPresentation>> m_outputs;
    const View* m_hoveredClose = nullptr;
    View* m_pressedClose = nullptr;
  };

} // namespace umbriel
