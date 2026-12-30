#pragma once
#include "config/config.h"
#include "config/workspaces.h"
#include "core/animated_value.h"
#include "core/close_snapshot_id.h"
#include "core/monotonic_easing.h"
#include "layout/layout.h"
#include "layout/layout_motion.h"
#include "workspace/displaced_workspace.h"
#include "workspace/tab_presenter.h"
#include "workspace/workspace_handle.h"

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
    enum class NamedScrollingColumnChange {
      Name,
      Order,
    };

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
    struct OwnedOutputIdentity {
      std::string connector;
      std::string make;
      std::string model;
      std::string serial;
    };
    const std::optional<OwnedOutputIdentity>& displacedFrom() const { return m_displacedFrom; }
    void setDisplacedFrom(const OutputIdentity& identity) {
      m_displacedFrom = OwnedOutputIdentity{
          .connector = std::string(identity.connector),
          .make = std::string(identity.make),
          .model = std::string(identity.model),
          .serial = std::string(identity.serial),
      };
    }
    void clearDisplacedFrom() { m_displacedFrom.reset(); }
    void updateDeclaration(WorkspaceDeclaration declaration) { m_declaration = std::move(declaration); }
    bool attached() const { return m_group != nullptr; }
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
    const std::shared_ptr<const DisplacedWorkspace>& displacedWorkspace() const { return m_displacedWorkspace; }
    void setDisplacedWorkspace(std::shared_ptr<const DisplacedWorkspace> origin) {
      m_displacedWorkspace = std::move(origin);
    }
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
    // Tiled view box used for presentation. Maximize-to-edges maps the
    // scrolling strip position back into the unstrutted usable area.
    wlr_box presentedTiledBox(const View* view, const Layout* layout = nullptr) const;
    // Resting tiled or fullscreen slot shifted by the live scrolling presentation offset.
    wlr_box scrolledTargetBox(const View* view, const Layout* layout = nullptr) const;
    // Tile box (including tab bar reserve) shifted by the live scrolling presentation offset.
    wlr_box scrolledTileBox(const View* view) const;
    // DesktopOutput box a fullscreen view rests in. A member of the scrolling strip keeps its column's position, so
    // scrolling still carries it off-screen.
    wlr_box fullscreenTargetBox(const View* view, const Layout* layout = nullptr) const;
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
    wlr_scene_tree* viewLayer(bool tiled) const { return tiled ? m_tiledLayer : m_floatingLayer; }
    wlr_scene_tree* tileShadowLayer() const { return m_tileShadowLayer; }
    wlr_scene_tree* fullscreenTree() const { return m_fullscreenTree; }
    // A scratchpad workspace's tree lives in the server's scratchpad tree, above its dim rect and blur.
    wlr_scene_tree* tree() const { return m_tree; }
    bool floatingLayerRaised() const;
    // The focused tile is drawn above floating fullscreen windows and, in scrolling, fullscreen in its column.
    bool liftedAboveFullscreen(const View* view) const;
    bool switchTransitionActive() const { return m_inSwitchTransition; }
    bool isSwitchTransitionView(const View* view) const;

    void setActive(bool active);
    void updateUrgent();
    // `raise` moves the view to the top of the floating stack and restacks it; a hover that only focuses passes
    // false and leaves the visual order alone. `settleLayers` decides whether focusing a tiled window settles the
    // floating layer back below fullscreen; hover and maintenance focus pass false to preserve it.
    void setFocusedView(View* view, bool raise = true, bool settleLayers = true);
    void focusAfterMinimize(View& replacement);
    void finishMinimizeHandoff();
    void syncFloatingStack(View* view);
    void restackFloatingViews();
    void raiseFloatingLayer();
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
    // True when no tiled window other than `view` is in the layout: `view` is the only tiled window, or would be the
    // only one once it attaches. The opening path needs that second form, before the view is in the layout.
    bool isOnlyTiledView(const View* view) const;
    // True when `view` is alone in its layout: a member of the sole scrolling column, or the only tiled window in
    // master and dwindle. A floating window never is.
    bool isAloneInLayout(const View* view) const;
    // The opening form of isAloneInLayout. An empty layout leaves the view in its own new column; otherwise only a
    // named scrolling column can join the existing one.
    bool wouldBeAloneInLayout(const View* view, std::string_view namedScrollingColumn, std::optional<int> order) const;
    // True when `view` is the only window sharing this workspace: no other tile and no other float. A pinned or
    // scratchpad window neither holds the workspace nor takes it.
    bool isOnlyVisibleView(const View* view) const;
    // Predict the first configure by applying the same insertion and full-width
    // transition that the mapped path will use on the authoritative layout.
    Layout::InitialSize initialMaximizedSize(View* view, const wlr_box& usable) const;
    // Predict the first configure for a view joining an existing named scrolling column.
    std::optional<Layout::InitialSize> initialNamedScrollingColumnSize(
        View* view, const wlr_box& usable, std::string_view group, std::optional<int> order, bool maximized
    ) const;
    // Reposition a tiled view after a late title selects its named scrolling-column rule.
    // The initial extent seeds a new column when its name has no existing member.
    // A name change permits a split; an order-only change preserves manual placement.
    void applyNamedScrollingColumnRule(
        View* view, std::optional<double> initialExtent, std::optional<int> initialExtentPx,
        NamedScrollingColumnChange change
    );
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
    // Gives the scrolling column `view` just created back the extent it had before it floated; joining a named column
    // keeps that column's established extent, so `ownsExtent` is false there. Returns whether `view` has a scrolling
    // column, which consumes the saved extent either way.
    bool restoreTileExtent(View& view, std::optional<int> extentPx, std::optional<double> extent, bool ownsExtent);
    void rememberStripRest(const View& view);
    // Arrange after fullscreen or maximize and reveal the tile unless it opened without taking focus.
    // Use `Now` when the client's next configure must already carry the new size.
    enum class ArrangeTiming : uint8_t { Now, NextFrame };
    void presentTileChange(View& view, ArrangeTiming timing, bool animate, bool reveal = true);
    // Maximizes a tiled window: its scrolling column spans the viewport, or in Dwindle and Master the tile fills the
    // layout area over the others. Arranges at the next frame.
    void setColumnFullWidth(View& view, bool fullWidth, bool animate);
    // Whether `view` may maximize (either kind) over the other tiles. In Dwindle and Master a tile never covers the
    // focused tile; with focus on a float or nowhere it may. Other layouts cover nothing, so always true.
    bool mayCover(const View& view) const;
    // Whether a tiled window opening without focus would be refused a maximize (either kind) here.
    bool refusesUnfocusedCover() const;
    // Ends the covering tile's maximize, both kinds.
    void endCovering();
    // Takes a fullscreen tile covering `view` out of fullscreen, for an explicit focus of a tile under it in Dwindle or
    // Master.
    void endFullscreenOver(const View& view);
    // The width fraction of `view`'s scrolling column, or nullopt when it is not in one.
    std::optional<double> columnWidthFraction(const View& view) const;
    // The width fraction a new scrolling column gets. Only meaningful on a scrolling workspace.
    double defaultColumnWidthFraction() const;
    // Applies a window rule's extent to `view`'s scrolling column, pixels over a fraction, and arranges at the next
    // frame. Does nothing when the view has no scrolling column.
    void setColumnExtent(View& view, std::optional<int> extentPx, std::optional<double> extent);
    // Keeps a closed tile's held snapshot until the tiles filling its space have redrawn at their new sizes.
    void holdCloseSnapshot(CloseSnapshotId snapshot);
    // Focus is about to move with a layout change: to an opening tile, or away from a closing one. Members keep drawing
    // the focus they show now until the next arrange ends; a member that arrange freezes for its clients keeps it until
    // the switch, so focus lands with the new layout.
    void deferFocusChrome();
    // Whether `view` records focus changes instead of drawing them; see deferFocusChrome.
    bool defersFocusChrome(const View* view) const;
    void arrange(bool animate = true);
    // Calculate boxes with a temporary tiling layout and apply them to the ordinary floating windows in a stacking
    // workspace. The active layout is never replaced or otherwise mutated. False when no window was placed. When the
    // focused window was placed and `focusedTarget` is set, it receives that window's final content box.
    bool arrangeFloatingWithLayout(LayoutMode mode, wlr_box* focusedTarget = nullptr);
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
    void refreshAloneRuleStates();
    void syncViewPresentation(View* view);
    View* focusReplacementForRemoval(const View* view) const;
    // The tab groups' presentation: bars, hidden tabs, and the questions only the bars can answer.
    TabPresenter& tabs() { return m_tabs; }
    const TabPresenter& tabs() const { return m_tabs; }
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
    void beginSwitchTransition();
    void showSwitchViews();
    void endSwitchTransition();
    void setSlideOffset(double x, double y);
    double slideX() const noexcept { return m_slideX; }
    double slideY() const noexcept { return m_slideY; }
    void applyLayoutConfig(ResolvedLayoutConfig layoutConfig);
    void rename(std::string name, size_t index, bool named);

    const std::vector<View*>& allViews() const noexcept { return m_views; }
    // Whether it holds a mapped window, other than `ignored`, from the moment it starts entering fullscreen until its
    // client has committed the exit.
    bool holdsFullscreenView(const View* ignored = nullptr) const;
    // Floating frames from back to front, matching their workspace stacking order.
    const std::vector<View*>& floatingStack() const noexcept { return m_floatingStack; }
    // Every view from back to front, in the order the scene draws their frames across the workspace's trees.
    std::vector<View*> stackingOrder() const;
    bool hasViews() const { return !m_views.empty(); }
    // Whether the workspace holds a mapped window of its own. Pinned windows belong to the output and only ride along
    // with its active workspace, so they never make a workspace occupied. Pruning must not rely on it, or a workspace
    // holding a pinned window could be destroyed.
    bool occupied() const;
    // Minimize every floating window here that can be, remembering the focus. When none is left to hide, restore
    // every minimized window here, however it was minimized, and return focus to where it was.
    void toggleShowDesktop();
    // Drop a view that unmaps or leaves this workspace as the focus a show-desktop toggle restores.
    void forgetShowDesktopFocus(const View* view);
    // Pull the scroll offset back into [0, maxScroll]. For removals and restored offsets only: a touchpad swipe
    // overscrolls on purpose.
    void clampScrollToRange();
    // Own every view close snapshot so it follows workspace visibility and translation: the workspace translates the
    // snapshot with its slides and hides it while the workspace is not showing. A scratchpad workspace is always
    // active, so its snapshots instead follow the pad's own visibility fade.
    // `tiled`: the snapshot is of a window in this workspace's tiled layer, so it fades in place under the floating
    // layer instead of over every window.
    void trackCloseSnapshot(CloseSnapshotId id, const wlr_box& outputBox, bool tiled);
    // A scratchpad workspace reads its pad's visibility fade here, so every caller presents its snapshots the same way.
    void syncCloseSnapshots();
    // Drop `view` from the running motion without touching its presentation; the caller now owns its box.
    void releaseLayoutMotion(View* view);
    // The running motion's progress, for the windows_move shader; null when no motion runs.
    const AnimatedValue* layoutMotionValue() const;
    // Advances the motion; true while it is still running.
    bool tickLayoutMotion(double nowMsec);
    // The size half of the running motion, while windows_resize animates it.
    bool layoutSizeAnimating() const { return m_motion.size.animating(); }
    bool layoutMotionWaiting() const { return m_motion.waiting; }
    // Ends a motion held for its clients as soon as the last of them has answered, on the commit that answered it.
    void releaseAnsweredLayoutHold();
    bool layoutMotionActive() const {
      return m_motion.waiting || m_motion.progress.animating() || !m_motion.views.empty();
    }
    // Explicit strip scrolling defers one hover refresh until its layout motion settles and the pointer moves.
    void deferScrollHoverFocus() { m_scrollHoverFocusDeferred = true; }
    bool scrollHoverFocusDeferred() const { return m_scrollHoverFocusDeferred; }
    void resumeScrollHoverFocus() { m_scrollHoverFocusDeferred = false; }

  private:
    void syncFloatingLayer();
    bool hasMinimizeFadeAbove(const View& view) const;

    void applyPositions(bool animate);
    wlr_box tiledTargetBox(const View* view, const wlr_box& usable, const Layout* layout = nullptr) const;
    std::unique_ptr<Layout> previewLayout() const;
    int layoutAttachIndex(const View* view) const;
    // Take `view` out of the layout while holding visible lanes still.
    void detachFromLayout(View* view);
    // Snap or animate every tiled member of the layout into its slot from wherever it is presented now.
    void applyTiledMotion(const wlr_box& usable, bool animate, double releasedScrollOffset);
    void startLayoutTimelines(double positionSpeed, double sizeSpeed);
    // Advances a motion held for its clients' redraw; true while it still holds.
    bool tickLayoutMotionWait(double nowMsec);
    bool layoutHoldAnswered() const;
    void releaseLayoutHold();
    bool heldOpenerAlive(const View* view) const;
    void resumeHeldOpeners();
    void endLayoutMotion();
    // Dwindle and Master maximize: the motion starts from the boxes on screen.
    void setTileMaximized(View& view, bool maximized, bool animate);
    bool tilesCover() const { return m_layoutMode == LayoutMode::Dwindle || m_layoutMode == LayoutMode::Master; }
    // In Dwindle and Master, the tile maximized (either kind) over the others, or nullptr.
    View* coveringTile() const;
    // In Dwindle and Master, a fullscreen tile, or nullptr.
    View* fullscreenTile() const;
    // Marks the tiles under the covering tile, keeps the covering tile on top, and clears the maximize flag of a window
    // the layout no longer maximizes.
    void syncCoveredTiles();
    void discardCloseSnapshots();
    const WorkspaceContext& m_context;
    WorkspaceGroup* m_group = nullptr;
    WorkspaceHandle m_handle;
    std::string m_name;
    size_t m_index = 0;
    // Keep positional privacy tied to the last output while this workspace is detached.
    std::optional<OwnedOutputIdentity> m_captureOutput;
    size_t m_captureIndex = 0;
    bool m_named = false;
    WorkspaceDeclaration m_declaration;
    std::optional<OwnedOutputIdentity> m_displacedFrom;
    bool m_transferred = false;
    bool m_active = false;
    bool m_scratchpad = false;
    std::shared_ptr<const DisplacedWorkspace> m_displacedWorkspace;
    std::shared_ptr<WorkspaceLaunchAnchor> m_launchAnchor = std::make_shared<WorkspaceLaunchAnchor>();
    std::vector<View*> m_views;
    std::vector<View*> m_floatingStack;
    std::unique_ptr<Layout> m_layout;
    ResolvedLayoutConfig m_layoutConfig;
    LayoutMode m_layoutMode = LayoutMode::Scrolling;
    std::optional<LayoutMode> m_layoutModeOverride;
    View* m_focusedView = nullptr;
    bool m_minimizeRaisePending = false;
    // The focus the last show-desktop toggle hid, restored with the windows.
    View* m_showDesktopFocus = nullptr;
    bool m_floatingLayerActive = false;
    bool m_inSwitchTransition = false;
    bool m_arrangePending = false;
    bool m_arrangeAnimate = true;
    std::vector<CloseSnapshotId> m_heldCloseSnapshots;
    // See deferFocusChrome; cleared by the arrange that ends it.
    bool m_focusChromeDeferred = false;
    // Draw the focus each member was given while deferred, except where it is still deferred.
    void applyDeferredFocusChrome();
    void releaseHeldCloseSnapshots();
    // The usable area the last applyPositions pass clamped floating windows
    // against. An arrange whose area is unchanged, such as a focus reveal, must not
    // reposition them.
    wlr_box m_lastArrangeUsable{};
    bool m_scrollHoverFocusDeferred = false;
    // Remembers the last state each occupancy question was answered in, so the answers are only recomputed when they
    // changed.
    bool m_refreshingAloneRules = false;
    std::vector<View*> m_lastAloneViews;
    size_t m_lastOnlyWindowCount = 0;
    View* m_lastOnlyWindowView = nullptr;
    uint64_t m_lastAloneGeneration = 0;
    double m_slideX = 0.0;
    double m_slideY = 0.0;
    std::vector<View*> m_switchViews;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_tileShadowLayer = nullptr;
    wlr_scene_tree* m_tiledLayer = nullptr;
    // Close and held snapshots of tiles, above the live tiles and below the floating layer.
    wlr_scene_tree* m_tiledSnapshotLayer = nullptr;
    wlr_scene_tree* m_floatingLayer = nullptr;
    wlr_scene_tree* m_fullscreenTree = nullptr;
    struct LayoutMotion {
      struct ViewEntry {
        View* view = nullptr;
        wlr_box from{};
        wlr_box to{};
        std::optional<wlr_fbox> presentedFrom;
        float direction = 1.0F;
      };
      // windows_move drives position and windows_resize size; the motion runs until both have settled. A timeline
      // restarted mid-flight with a spring carries the members' speed and runs the physics solver, whose value is the
      // progress itself rather than a curve over time.
      AnimatedValue progress;
      MonotonicEasing geometryCurve;
      bool progressPhysics = false;
      AnimatedValue size;
      MonotonicEasing sizeCurve;
      bool sizePhysics = false;
      // The timelines have not started yet, because a resized member's or an opener's client has not redrawn at its
      // new size. waitStartMsec is the animation clock at the first held frame. animateAfterWait starts windows_move
      // and windows_resize from the held boxes once the hold ends, instead of switching in one frame.
      bool waiting = false;
      bool animateAfterWait = false;
      double pendingPositionSpeed = 0.0;
      double pendingSizeSpeed = 0.0;
      std::optional<double> waitStartMsec;
      struct Opener {
        View* view = nullptr;
        wlr_box box{};
      };
      std::vector<Opener> openers;
      std::vector<const View*> frozen;
      std::vector<ViewEntry> views;

      // Every member keeps its size along the axis, so they all move by whole displacements.
      bool pureMove(bool vertical) const;
    };
    LayoutMotion m_motion;
    struct TrackedCloseSnapshot {
      CloseSnapshotId id = kInvalidCloseSnapshot;
      wlr_box canvas{};
      bool inTree = false; // under m_tree, so it already follows the workspace slide
      double capturedSlideX = 0.0;
      double capturedSlideY = 0.0;
    };
    std::vector<TrackedCloseSnapshot> m_trackedCloseSnapshots;
    TabPresenter m_tabs{*this};
  };

} // namespace umbriel
