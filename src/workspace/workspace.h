#pragma once
#include "config/config.h"
#include "config/workspaces.h"
#include "layout/layout.h"
#include "workspace/column_extents.h"
#include "workspace/floating_stack.h"
#include "workspace/focus_memory.h"
#include "workspace/named_columns.h"
#include "workspace/switch_transition.h"
#include "workspace/tab_presenter.h"
#include "workspace/tile_cover.h"
#include "workspace/tile_projection.h"
#include "workspace/workspace_handle.h"
#include "workspace/workspace_home.h"
#include "workspace/workspace_occupancy.h"
#include "workspace/workspace_reflow.h"
#include "workspace/workspace_snapshots.h"
#include "workspace/workspace_trees.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wlr_scene_tree;
struct wlr_scene_node;

namespace umbriel {

  class DwindleLayout;
  class MasterStackLayout;
  class DesktopOutput;
  class ScrollingLayout;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct WorkspaceContext;

  // Launch tokens keep this indirection alive while a window is pending. The
  // workspace clears the pointer before destruction, so token expiry and
  // output removal never leave a dangling placement target.
  struct WorkspaceLaunchAnchor {
    Workspace* workspace = nullptr;
    size_t pendingViews = 0;
  };

  enum class LayoutAttachOrigin {
    ExistingView,
    OpeningView,
    MovedView,
  };

  class Workspace {
  public:
    // Without a group it is parked: named, but on no output until one can hold it.
    Workspace(
        const WorkspaceContext& context, WorkspaceHandle handle, ResolvedWorkspace resolved,
        WorkspaceDeclaration declaration, WorkspaceGroup* group = nullptr, size_t index = 0
    );
    // A scratchpad's workspace: outside every output's inventory and the ext-workspace protocol, drawn in the server's
    // scratchpad tree. It stays active; ScratchpadManager shows and hides its windows one by one.
    Workspace(
        const WorkspaceContext& context, WorkspaceGroup& group, std::string_view scratchpadName,
        ResolvedLayoutConfig layoutConfig
    );
    ~Workspace();

    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    WorkspaceGroup* group() const { return m_group; }
    const std::string& id() const { return m_handle.id(); }
    const std::string& name() const { return m_name; }
    // True for an explicit configured or runtime-created name. Anonymous positional labels leave this false.
    bool named() const { return m_named; }
    WorkspaceOrigin origin() const { return m_declaration.origin; }
    bool persistent() const { return m_declaration.persistent; }
    void setPersistent(bool persistent) { m_declaration.persistent = persistent; }
    const std::string& homeOutput() const { return m_declaration.homeOutput; }
    std::optional<int> order() const { return m_declaration.order; }
    void updateDeclaration(WorkspaceDeclaration declaration) { m_declaration = std::move(declaration); }
    WorkspaceHome& home() { return m_home; }
    const WorkspaceHome& home() const { return m_home; }
    bool attached() const { return m_group != nullptr; }
    // The output it is on, or null while it is parked.
    DesktopOutput* output() const;
    // On an output that is powered and on the desktop. A workspace on a powered-off output keeps its name, but
    // automatic placement must not send windows or focus to a blank screen.
    bool onPoweredOutput() const;
    void detachFromGroup();
    void attachToGroup(WorkspaceGroup& group, size_t index);
    void transferTo(WorkspaceGroup& group, size_t index);
    // Whether clients see the workspace on its output. A group keeps one reserved for a launch out of sight.
    void setListed(bool listed);
    bool transferred() const { return m_transferred; }
    void setTransferred(bool transferred) { m_transferred = transferred; }
    size_t index() const { return m_index; }
    bool active() const { return m_active; }
    bool scratchpad() const { return m_scratchpad; }
    bool captureBlocked() const;
    void rememberCaptureContext();
    std::shared_ptr<WorkspaceLaunchAnchor> reserveForLaunch() const { return m_launchAnchor; }
    bool launchReserved() const { return m_launchAnchor.use_count() > 1; }
    bool hasPendingLaunchView() const { return m_launchAnchor->pendingViews > 0; }
    void invalidateLaunchReservations();
    Layout& layout() { return *m_layout; }
    const Layout& layout() const { return *m_layout; }
    // The one place a layout is downcast. Null unless this workspace is scrolling, so callers that need scroll offsets,
    // column positions, or row weights ask for the layout that has them instead of asking every layout a question only
    // this one can answer.
    ScrollingLayout* scrollingLayout();
    const ScrollingLayout* scrollingLayout() const;
    bool scrollingVertical() const;
    // Logical output area left after layer-shell exclusive zones.
    wlr_box usableArea() const;
    // Layer-shell usable area with this workspace's configured struts applied.
    // Normal tiled layout uses this box; floating, maximize-to-edges, and
    // fullscreen deliberately use their broader areas.
    wlr_box tiledArea() const;
    // Primary extent the strip scrolls within, less edge padding on both sides.
    // At least 1, so callers can divide by it.
    int scrollViewportExtent() const;
    DwindleLayout* dwindleLayout();
    MasterStackLayout* masterLayout();
    const ResolvedLayoutConfig& layoutConfig() const { return m_layoutConfig; }
    bool inTabGroup(const View* view) const;
    LayoutMode layoutMode() const { return m_layoutMode; }
    // Runtime layout override set by workspace-set-layout. Empty = the configured mode applies. A config reload clears
    // it and reasserts the configured mode; window open/close keeps it (reconcileDynamic re-applies).
    std::optional<LayoutMode> layoutModeOverride() const { return m_layoutModeOverride; }
    void overrideLayoutMode(LayoutMode mode);
    void clearLayoutModeOverride() { m_layoutModeOverride.reset(); }
    // Adopts an override without laying out again, for a workspace that has no windows yet.
    void restoreLayoutModeOverride(std::optional<LayoutMode> mode) { m_layoutModeOverride = mode; }
    View* focusedView() const { return m_focusedView; }
    wlr_scene_tree* viewLayer(bool tiled) const { return tiled ? m_trees.tiles() : m_trees.floating(); }
    wlr_scene_tree* tileShadowLayer() const { return m_trees.tileShadows(); }
    wlr_scene_tree* fullscreenTree() const { return m_trees.fullscreen(); }
    // A scratchpad workspace's tree lives in the server's scratchpad tree, above its dim rect and blur.
    wlr_scene_tree* tree() const { return m_trees.windows(); }
    // Whether the overview is up, which presents every output's workspaces.
    bool inOverview() const;
    // Whether it is drawn: active, sliding in or out, or presented by the overview.
    bool onShow() const;
    // The same for one window, which a scratchpad's workspace shows and hides on its own.
    bool presents(const View& view) const;

    // Owners of one aspect each, which answer for it. What changes them goes through the operations further down.
    // The tab groups' presentation: bars, hidden tabs, and the questions only the bars can answer.
    const TabPresenter& tabs() const { return m_tabs; }
    const WorkspaceReflow& reflow() const { return m_reflow; }
    const TileProjection& projection() const { return m_projection; }
    const FloatingStack& floating() const { return m_floating; }
    const TileCover& cover() const { return m_cover; }
    const WorkspaceOccupancy& occupancy() const { return m_occupancy; }
    const ColumnExtents& extents() const { return m_extents; }
    const NamedColumns& namedColumns() const { return m_namedColumns; }
    const FocusMemory& focusMemory() const { return m_focusMemory; }
    // Driven by WorkspaceSlide alone.
    SwitchTransition& transition() { return m_transition; }
    const SwitchTransition& transition() const { return m_transition; }

    // Gives `view`'s scrolling column the extent a window rule asks for, pixels over a fraction.
    void applyTileExtent(View& view, std::optional<int> px, std::optional<double> fraction, bool animate = true) {
      m_extents.set(view, px, fraction, animate);
    }
    // Gives the scrolling column `view` just created back the extent it had before it floated. Returns whether it has
    // one, which consumes the saved extent.
    bool restoreTileExtent(View& view, std::optional<int> px, std::optional<double> fraction) {
      return m_extents.restore(view, px, fraction);
    }
    // A window rule names another column, or another row of it, for `view`. The extent seeds a new column.
    void
    columnRuleChanged(View& view, std::optional<int> px, std::optional<double> fraction, NamedColumns::Change change) {
      m_namedColumns.applyRule(&view, px, fraction, change);
    }
    // `view` started or stopped floating, or entered or left fullscreen.
    void floatingChanged(View& view) { m_floating.sync(&view); }
    // A window came back to this workspace's trees from fullscreen or a drag, on top of the ones it belongs under.
    void windowRehomed() { m_floating.restack(); }
    void windowRaised() { m_floating.raiseLayer(); }
    // The user picked `view`: a tile covering it leaves fullscreen.
    void tilePicked(const View& view) { m_cover.endFullscreenOver(view); }
    // Ends the covering tile's maximize, both kinds.
    void endCovering() { m_cover.end(); }
    // The focused window is being minimized and `successor` takes over, raised once the fade out ends.
    void focusedWindowMinimized(View& successor) { m_focusMemory.handOver(successor); }
    void minimizeFadeEnded() { m_focusMemory.finishHandOver(); }
    void toggleShowDesktop() { m_focusMemory.toggleShowDesktop(); }
    // `view` is unmapping and still in the layout, which decides who takes its focus.
    void windowUnmapping(const View& view) { m_focusMemory.forget(&view); }
    // Owns the snapshot a window left, which had been drawn at `box`, among the tiles or over them.
    void windowSnapshotted(CloseSnapshotId id, const wlr_box& box, bool tiled) { m_snapshots.track(id, box, tiled); }
    // `view` has unmapped: it leaves the layout. The snapshot of a tile stays until the others filled its place.
    void windowUnmapped(View& view, CloseSnapshotId snapshot);
    // Tells every window whether it is alone when that changed, ahead of the arrange that would.
    void refreshAloneRules() { m_occupancy.refreshRules(); }
    // A client's commit can be the redraw a waiting reflow holds for.
    void clientCommitted() { m_reflow.releaseAnswered(); }
    // Focus is moving for a reflow about to start: its chrome changes when the tiles do.
    void deferFocusChrome() { m_reflow.deferFocusChrome(); }
    void releaseMotion(View& view) { m_reflow.release(&view); }
    bool tickReflow(double nowMsec) { return m_reflow.tick(nowMsec); }
    // A window's title, app id or urgency changed, which its tab shows.
    void tabLabelChanged(const View& view) { m_tabs.memberChanged(&view); }
    void refreshTabs() { m_tabs.sync(); }
    // The pad this workspace belongs to faded a step further.
    void padFaded() { m_snapshots.sync(); }

    void setActive(bool active);
    void updateUrgent();
    // `raise` moves the view to the top of the floating stack and restacks it; a hover that only focuses passes
    // false and leaves the visual order alone. `settleLayers` decides whether focusing a tiled window settles the
    // floating layer back below fullscreen; hover and maintenance focus pass false to preserve it.
    void setFocusedView(View* view, bool raise = true, bool settleLayers = true);
    void addView(
        View* view, bool attachToLayout = true, LayoutAttachOrigin origin = LayoutAttachOrigin::ExistingView,
        bool reconcile = true
    );
    View* removeView(View* view, bool reconcile = true);
    // Take over the pinned members of another workspace on this output without reconciling the group, so it is safe
    // during activation and inventory reconciliation.
    void adoptPinnedViews(Workspace& from);
    void layoutAttach(
        View* view, std::optional<double> initialExtent = std::nullopt,
        std::optional<int> initialExtentPx = std::nullopt, LayoutAttachOrigin origin = LayoutAttachOrigin::ExistingView
    );
    void exitFullscreenForIncomingView(const View* joining);
    // Predict the first configure by applying the same insertion and full-width
    // transition that the mapped path will use on the authoritative layout.
    Layout::InitialSize initialMaximizedSize(View* view, const wlr_box& usable) const;
    // Take back a window whose layout slot the caller restores, with its claim on its named column's extent.
    void rejoin(View* view, bool ownsNamedScrollingColumnExtent);
    void layoutDetach(View* view, bool animate = false);
    // What a tile leaves behind when its view starts floating: where the layout drew it, and the column extent to
    // restore if the view tiles again. `slot` is empty when the view was not in the layout.
    struct ReleasedTile {
      std::optional<wlr_box> slot;
      std::optional<double> extent;
      bool remaximize = false;
    };
    // Takes `view` out of the layout so it can float, settling any pending arrange first so the slot does not depend
    // on frame timing. A full-width column gives up that state with it.
    ReleasedTile releaseTile(View& view);
    void rememberStripRest(const View& view);
    // Arrange after fullscreen or maximize and reveal the tile unless it opened without taking focus.
    // Use `Now` when the client's next configure must already carry the new size.
    enum class ArrangeTiming : uint8_t { Now, NextFrame };
    void presentTileChange(View& view, ArrangeTiming timing, bool animate, bool reveal = true);
    // Maximizes a tiled window: its scrolling column spans the viewport, or in Dwindle and Master the tile fills the
    // layout area over the others. Arranges at the next frame.
    void setColumnFullWidth(View& view, bool fullWidth, bool animate);
    void arrange(bool animate = true);
    // Record that the layout is stale instead of rebuilding it now. The work runs once, before the next frame, however
    // many times this is called in between: a touchpad swipe marks on every motion event, and unrelated paths reached
    // in the same frame (a focus change, a config reload, a client's fullscreen commit) coalesce into one arrange.
    // Prefer this to arrange(). Call arrange() directly only when the code immediately afterwards reads the
    // arranged geometry back out of the layout, or when protocol state and size must land in one configure before the
    // next frame. targetBox() is the only thing arrange() produces that is not simply applied to the scene.
    void markArrange(bool animate = true);
    void flushArrange();
    bool arrangePending() const { return m_arrangePending; }
    // Arranges a temporary layout for inspection without applying rules,
    // configuring clients, or changing the live layout/presentation.
    std::unique_ptr<Layout> previewArrangedLayout() const;
    // A copy of the live layout, not arranged; null when it cannot be copied.
    std::unique_ptr<Layout> previewLayout() const;
    void ensureFocusedVisible();
    void activateFocusedColumn();
    // Re-applies the centering policy after the focused column's extent changed, instead of only fitting it.
    void reevaluateFocusedColumn();
    void revealMovedFocusedColumn(int previousColumn);
    // A removal hands focus to a survivor while the column focus came from is leaving, so the reveal that follows can
    // only fit: the removal itself is what judges the pair.
    void noteRemovalOfFocusedColumn(int columnIndex);
    double scrollFractionToReveal(const View* view) const;
    void applyVisibility();
    void applyLayoutConfig(ResolvedLayoutConfig layoutConfig);
    void rename(std::string name, size_t index, bool named);

    const std::vector<View*>& allViews() const noexcept { return m_views; }
    // Whether it holds a mapped window, other than `ignored`, from the moment it starts entering fullscreen until its
    // client has committed the exit.
    bool holdsFullscreenView(const View* ignored = nullptr) const;
    bool hasViews() const { return !m_views.empty(); }
    // Pull the scroll offset back into [0, maxScroll]. For removals and restored offsets only: a touchpad swipe
    // overscrolls on purpose.
    void clampScrollToRange();
    // Explicit strip scrolling defers one hover refresh until its layout motion settles and the pointer moves.
    void deferScrollHoverFocus() { m_scrollHoverFocusDeferred = true; }
    bool scrollHoverFocusDeferred() const { return m_scrollHoverFocusDeferred; }
    void resumeScrollHoverFocus() { m_scrollHoverFocusDeferred = false; }

    // Take `view` out of the layout while holding visible lanes still. layoutDetach() also settles the strip and
    // arranges.
    void detachFromLayout(View* view);

  private:
    // What attaching and transferring share: the group's output becomes this workspace's, then its members'.
    void joinGroup(WorkspaceGroup& group, size_t index);
    void refreshGroupMembers();
    // The scrolling layout while there is an output to scroll it on.
    ScrollingLayout* placedStrip();
    void insertIntoLayout(View* view);
    int layoutAttachIndex(const View* view) const;
    const WorkspaceContext& m_context;
    WorkspaceGroup* m_group = nullptr;
    WorkspaceHandle m_handle;
    std::string m_name;
    size_t m_index = 0;
    bool m_named = false;
    WorkspaceDeclaration m_declaration;
    WorkspaceHome m_home;
    bool m_transferred = false;
    bool m_active = false;
    bool m_scratchpad = false;
    std::shared_ptr<WorkspaceLaunchAnchor> m_launchAnchor = std::make_shared<WorkspaceLaunchAnchor>();
    std::vector<View*> m_views;
    std::unique_ptr<Layout> m_layout;
    ResolvedLayoutConfig m_layoutConfig;
    LayoutMode m_layoutMode = LayoutMode::Scrolling;
    std::optional<LayoutMode> m_layoutModeOverride;
    View* m_focusedView = nullptr;
    bool m_arrangePending = false;
    bool m_arrangeAnimate = true;
    bool m_scrollHoverFocusDeferred = false;
    WorkspaceTrees m_trees;
    TabPresenter m_tabs{*this};
    TileProjection m_projection;
    WorkspaceSnapshots m_snapshots;
    WorkspaceReflow m_reflow;
    SwitchTransition m_transition;
    FocusMemory m_focusMemory;
    FloatingStack m_floating{*this, m_trees};
    TileCover m_cover{*this};
    WorkspaceOccupancy m_occupancy{*this};
    ColumnExtents m_extents{*this};
    NamedColumns m_namedColumns{*this, m_extents};
  };

} // namespace umbriel
