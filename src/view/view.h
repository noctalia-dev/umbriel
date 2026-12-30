#pragma once
#include "config/config.h"
#include "core/animation.h"
#include "scene/chrome_attachment.h"
#include "scene/node.h"
#include "view/decoration.h"
#include "view/deferred_unfullscreen.h"
#include "view/drag_physics.h"
#include "view/effects.h"
#include "view/floating.h"
#include "view/presentation.h"
#include "view/window_region.h"
#include "xwayland/wm_icon.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <expected>
#include <memory>
#include <optional>
#include <pixman.h>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}
struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_ext_image_capture_source_v1;
struct wlr_foreign_toplevel_handle_v1;
struct wlr_output;
struct wlr_scene;
struct wlr_scene_tree;
struct wlr_scene_rect;
struct wlr_subsurface;
struct wlr_surface;
struct wlr_xdg_popup;
struct wlr_xdg_dialog_v1;
struct wlr_xdg_toplevel;
struct wlr_xdg_toplevel_decoration_v1;
struct wlr_xdg_toplevel_icon_v1;
struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;

namespace umbriel {

  class Server;
  class Output;
  class SsdFrame;
  class ScratchpadManager;
  class Workspace;
  enum class LayoutAttachOrigin;
  struct CloseSnapshotOverrides;
  struct OutputIdentity;
  struct ResolvedWindowRule;
  struct WorkspaceLaunchAnchor;
  struct DisplacedWorkspace;
  struct SizeHints;
  struct XwaylandFrameExtents;
  struct XwaylandRegion;

  class View : public SceneNode, public Animatable {
  public:
    View(Server& server, wlr_xdg_toplevel* toplevel);
    View(Server& server, wlr_xwayland_surface* xsurface);
    ~View() override;

    View(const View&) = delete;
    View& operator=(const View&) = delete;

    // The shell role behind this window: exactly one of these is non-null.
    wlr_xdg_toplevel* toplevel() const { return m_toplevel; }
    wlr_xwayland_surface* xwaylandSurface() const { return m_xsurface; }
    bool xwayland() const { return m_xsurface != nullptr; }
    // X pixels per layout unit in an X11 window: the scale of its output when X11 clients see outputs at their
    // physical resolution, else 1.
    double xwaylandScale() const { return m_xScale; }
    wlr_surface* rootSurface() const;
    // The bounding shape of an X11 window, or null when `surface` has none.
    const pixman_region32_t* surfaceShape(wlr_surface* surface) const;
    // Null when the client has not set one. X11 windows report their WM_CLASS class as the app id.
    const char* title() const;
    const char* appId() const;
    // Role state. For xdg toplevels `scheduled` is what the next configure carries and `current` what the client
    // acknowledged; an X11 window has no acknowledgement, so both read the state last sent to it.
    bool scheduledFullscreen() const;
    bool currentFullscreen() const;
    bool scheduledMaximized() const;
    bool currentMaximized() const;
    bool scheduledActivated() const;
    bool acceptsKeyboardFocus() const;
    // An X11 utility window transient for another window whose WM_HINTS refuse keyboard input, such as a completion
    // list. It never takes the keyboard from its parent and opens where its client placed it.
    bool passiveXwaylandUtility() const;
    void setActivatedState(bool activated);
    // Take X input focus back for an X11 window that stayed activated while one of its menus held it; a no-op for xdg
    // toplevels.
    void reclaimXwaylandFocus();
    // Tell the client nothing of it is visible, so it can stop drawing and animating; a no-op for X11 windows.
    void setSuspendedState(bool suspended);
    // True once the client has been sent the suspended state; always false for X11 windows and xdg clients older than
    // version 6, which cannot receive it.
    bool suspended() const;
    // True while the latest configure is still queued, or sent but not yet acknowledged and committed. Always false for
    // X11 windows, which acknowledge nothing.
    bool configureOutstanding() const;
    // True once the latest configure has been sent and acknowledged, whether or not a commit has applied it yet.
    bool configureAcknowledged() const;
    // True while the shared scene draws the window: its frame and every ancestor are enabled.
    bool presented() const;
    void updateDimBehind();
    // Suspends a mapped window that is neither presented nor drawn off the scene, and resumes it otherwise. Callers
    // schedule it through Server::scheduleSuspensionSync.
    void syncSuspendedState();
    void setFullscreenState(bool fullscreen);
    // `present` as in applyDynamicRules.
    void setMaximizedState(bool maximized, bool present = true);
    void requestClose();
    [[nodiscard]] std::expected<void, std::string> killClient();
    // The client's window geometry in surface-local coordinates.
    wlr_box geometryBox() const;
    SizeHints sizeHints() const;
    struct ClientSize {
      int width = 0;
      int height = 0;
    };
    // The size the compositor last configured (0 before any configure), and the size the client last committed to.
    ClientSize scheduledSize() const;
    ClientSize currentSize() const;
    using SurfaceIterator = void (*)(wlr_surface* surface, int sx, int sy, void* data);
    // Every surface of the window, and every xdg popup surface under it (X11 menus are separate windows).
    void forEachSurface(SurfaceIterator iterator, void* data) const;
    void forEachPopupSurface(SurfaceIterator iterator, void* data) const;
    struct IconBufferInfo {
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t scale = 0;
      uint32_t format = 0;
    };
    struct [[nodiscard]] ExportedIconShm {
      int fd = -1;
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t stride = 0;
      uint32_t format = 0;
    };
    const std::optional<std::string>& xdgTag() const { return m_xdgTag; }
    // The sandbox engine of the wp_security_context_v1 this window's client connected through; unset outside one and
    // for X11 windows. Fixed for the window's lifetime, so rule caches need not key on it.
    const std::optional<std::string>& sandboxEngine() const { return m_sandboxEngine; }
    // The title the window mapped with, or the current one before it maps.
    std::optional<std::string_view> initialTitle() const;
    const std::string& iconName() const { return m_iconName; }
    uint64_t iconSerial() const { return m_iconSerial; }
    std::optional<IconBufferInfo> iconBufferInfo() const;
    std::optional<ExportedIconShm> exportIconShm() const;
    static const wlr_xdg_toplevel_icon_v1_buffer* selectBestIconBuffer(const wlr_xdg_toplevel_icon_v1* icon);
    ContentType contentType() const { return m_contentType; }
    // The view's frame: it carries the position, parent, stacking order, and visibility of the whole window. Its
    // content tree (surfaces, borders, backdrop, blur, and animation effects) sits at (0, 0) inside it, above the
    // shadow.
    wlr_scene_tree* sceneTree() const { return m_sceneTree; }
    // Refreshes the animation and persistent effect slots on the view's own trees, or on an overview card's `target`,
    // `border`, and `surface`, gated by `gate` and driven by `cardOutput`.
    void syncAnimationEffects(
        wlr_scene_tree* target = nullptr, wlr_scene_node* border = nullptr, wlr_scene_node* surface = nullptr,
        const BorderEffectGate* gate = nullptr, Output* cardOutput = nullptr, float scale = 1.0F,
        wlr_scene_blur* backdrop = nullptr, wlr_scene_blur* titlebarBackdrop = nullptr
    );
    ViewEffects& effects() { return m_effects; }
    EffectSlot& effectSlot(EffectKind kind) { return m_effects.slot(kind); }
    const EffectSlot& effectSlot(EffectKind kind) const { return m_effects.slot(kind); }
    bool effectSelectionPending() const { return m_effectSelectionIdle != nullptr; }
    void refreshEffectSelection();
    wlr_scene_tree* captureTree() const;
    bool captureBlocked() const { return m_captureBlocked; }
    void refreshCaptureProtection();
    bool mapped() const { return m_mapped; }
    // The pid of the application process, or -1 when it is unknown (an X11 client that sets no _NET_WM_PID).
    pid_t pid() const;
    // Attachments share their placement root's workspace, output, visibility and pinned state.
    Workspace* workspace() const { return m_attachedTo != nullptr ? m_attachedTo->workspace() : m_workspace; }
    // The output currently presenting this view. Unassigned views follow the
    // preferred output until they are attached to a workspace.
    Output* currentOutput() const;
    // Effective optional window-rule override used by tearing diagnostics.
    std::optional<bool> tearingRuleOverride();
    bool confinePointer();
    double touchpadScrollFactor();
    bool allowsShortcutsInhibit();
    // A `background_render` rule applies: while hidden, the window stays unsuspended and gets frame callbacks at its
    // output's refresh rate.
    bool backgroundRender() const { return m_backgroundRender; }
    bool onActiveWorkspace() const {
      return m_attachedTo != nullptr ? m_attachedTo->onActiveWorkspace() : m_onActiveWorkspace;
    }
    bool tiled() const { return m_tiled; }
    bool floating() const { return !m_tiled; }
    bool floatedByStackingLayout() const { return m_floatedByStackingLayout; }
    // In the workspace's only tiled column, whatever the number of windows that column holds.
    bool isAloneInLayout() const;
    bool isOnlyWindowOnWorkspace() const;
    const std::optional<std::string>& namedScrollingColumnName() const { return m_namedScrollingColumnName; }
    std::optional<int> namedScrollingColumnOrder() const { return m_namedScrollingColumnOrder; }
    bool pinned() const { return m_attachedTo != nullptr ? m_attachedTo->pinned() : m_pinned; }
    // True when unpinning puts the window back in the tiled layout, because
    // that is where it was pinned from.
    bool restoresTiledOnUnpin() const { return m_restoreTiledAfterUnpin; }
    bool maximizedToEdges() const { return m_maximizedToEdges; }
    bool floatingMaximized() const { return m_floatingMaximized; }
    // Fullscreen for layout purposes follows the state already scheduled for the next configure.
    bool layoutFullscreen() const;
    bool urgent() const { return m_urgent; }
    // The mapped window the client named as this one's parent (xdg parent or X11 WM_TRANSIENT_FOR), or null.
    View* shellParent() const;
    // Attachments share their parent's placement. X11 attaches tools, xdg-shell attaches modal dialogs.
    bool attached() const { return m_attachedTo != nullptr; }
    bool attachedUtility() const { return attached() && xwayland(); }
    // The views attached to this window, oldest first.
    std::span<View* const> attachments() const { return m_attachments; }
    // The window at the bottom of this one's attachment chain, which is where its placement lives; itself when it is
    // not attached.
    View* placementRoot();
    const View* placementRoot() const;
    // Modal groups send input to the topmost dialog. Tools and their parent take input independently.
    View* inputDelegate();
    bool blocked() const { return !xwayland() && !m_attachments.empty(); }
    // The toplevel's xdg-dialog-v1 object. Its modality can change or go away while the window is mapped.
    void setDialog(wlr_xdg_dialog_v1* dialog);
    // The window id the ext-foreign-toplevel protocol hands to clients, which the IPC surface reuses verbatim for its
    // own window identity. Null only while no ext handle exists (the handle lives for the whole map lifetime).
    const char* extForeignIdentifier() const { return m_extForeign != nullptr ? m_extForeign->identifier : nullptr; }
    wlr_ext_foreign_toplevel_handle_v1* extForeignHandle() const { return m_extForeign; }
    bool prepareCaptureScaleClient(wl_client* client, float initialFactor);
    void setCaptureScaleOverride(wl_client* client, float factor);
    void removeCaptureScaleController(wl_client* client);
    // Seat-global activation, tracked independently of the per-workspace focus
    // state the IPC `focused` field reports.
    bool activated() const { return m_activated; }
    // Window-geometry box the client has pixels for: its committed geometry, widened towards the size this view was
    // configured to when the surface already holds those pixels. A tiled client that acks a configure and redraws
    // without updating set_window_geometry would otherwise be presented, and cropped, at its old size.
    wlr_box committedContentBox() const;
    int presentedWidth(const wlr_box& target) const;
    int presentedHeight(const wlr_box& target) const;
    // Canonical box currently presented by this view. The normal scene and overview cards both project this state, so
    // position and size transitions cannot diverge between the two render paths.
    const wlr_box& presentedBox() const { return m_presentedBox; }
    // Effective layout-coordinate content box, including ancestor presentation corrections.
    wlr_fbox fractionalPresentedBox() const;
    float presentedOpacity() const { return effectiveOpacity(); }
    // The drop shadow the scene draws for this view, and whether it sits in the workspace's tile shadow layer rather
    // than under the view's own frame. Overview cards mirror it so they match the window they swap with.
    const wlr_scene_shadow* shadowNode() const { return m_decoration.shadowNode(); }
    bool shadowPooled() const { return m_decoration.shadowPooled(); }
    // Border colors after this window's rule overrides; overview cards draw with the same ones.
    const Config::Colors::Border& borderColors() const { return m_decoration.borderColors(); }
    // Called when the decoration object is created or destroyed (null) and for each mode request.
    void setXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration);
    void setLegacyDecorationPreference(std::optional<bool> serverSide);
    int titleBarHeight() const;
    // The title bar, or the attached chrome, that shares this window's frame.
    ChromeFrame chromeFrame() const;
    void syncSsdFrame();
    SsdFramePoint ssdFramePointAt(double lx, double ly) const;
    SsdFrame* ssdFrame() const { return m_ssdFrame.get(); }
    // Border widths and corner_radius after this window's rule overrides; overview cards draw with the same ones.
    int decorationBorderWidth() const { return m_decoration.borderWidth(); }
    int decorationOuterBorderWidth() const { return m_decoration.outerBorderWidth(); }
    int decorationCornerRadius() const { return m_decoration.cornerRadius(); }
    // Padding of this window's border preset, 0 without one.
    int borderEffectPadding() const { return m_effects.borderPadding(); }
    bool borderUnfocused();
    // Opacity multiplier the overview applies to windows it leaves on screen (pinned ones) while it opens and closes.
    void setOverviewOpacity(float opacity);
    // Runtime opacity override actions (window-set-opacity / window-modify-opacity).
    void setOpacityOverride(double opacity);
    void modifyOpacityOverride(double delta);
    void clearOpacityOverride();
    wlr_scene_tree* homeTree() const;
    // The toplevel view owning `surface` after walking xdg popup parents, or
    // nullptr when the surface is not under a view (layer surfaces, cursors).
    static View* fromSurface(wlr_surface* surface);
    // Workspace installs this so a view can report that a fact its workspace's arrangement reads changed (title bar
    // height, pinned state, alone state) without deciding the arrangement itself.
    using PlacementObserver = void (*)(Workspace& workspace);
    static void setPlacementObserver(PlacementObserver observer) { s_placementObserver = observer; }

    // Mechanism only: applies seat keyboard, activation chrome, and raise. Policy lives in FocusManager::focusView; do
    // not call from input/event code. `withKeyboard` is false while overview owns the seat: chrome and activation still
    // update, the keyboard enter is deferred to the close.
    // `raise` lifts the view to the top of its stack; a hover that only focuses passes false so the visual order
    // keeps the window the pointer swept across underneath.
    void applySeatFocus(bool withKeyboard = true, bool raise = true);
    void setForeignActivated(bool activated);
    // The X screen moved relative to the layout: send an X11 window its geometry again.
    void resyncXwaylandGeometry();
    // The shell role is gone: tears the view down and removes it from the server, which deletes it.
    void roleDestroyed();
    void setUrgent(bool urgent);
    // The window has focus: end its urgency and withdraw the X11 state that asked for it.
    void acknowledgeAttention();
    // Activation can arrive after the XDG role exists but before its first buffer. Preserve its provenance until map,
    // when the window's final metadata is available for rule matching.
    void deferActivation(bool trusted);
    // Focus ring only. Public alongside setForeignActivated because both are
    // activation chrome the focus manager drives from outside.
    // While the workspace defers focus chrome, a layout member records `focused` instead of drawing it.
    void setBorderFocused(bool focused);
    // Draw the focus a deferred setBorderFocused recorded, if any.
    void applyDeferredBorderFocus();
    // Jump focus appearance and unfocused dim to their targets. For views revealed after focus changed while
    // they were hidden, so the reveal does not replay the transition.
    void settleFocusChrome();
    void setWorkspace(Workspace* workspace, bool attachToLayout = true);
    void setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    // A move the user asked for: the view belongs where it lands, and any displaced home is dropped.
    void moveToWorkspace(Workspace* workspace, bool attachToLayout = true);
    void moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    void detachWorkspace();

    // The output, workspace, and layout member to restore after output loss.
    // A still-live refuge output records its native members before displaced
    // windows enter, so its own layout cannot be polluted by the evacuation.
    // The snapshot itself never owns a View pointer.
    struct DisplacedHome {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
      std::shared_ptr<const LayoutSnapshot> layoutSnapshot;
      LayoutMemberId layoutMember = 0;
      bool ownsNamedScrollingColumnExtent = false;
      // A late owner width can settle while this window is temporarily attached
      // to another output. Replay it after restoring the captured home layout.
      std::optional<int> pendingNamedScrollingColumnExtentPx;
      std::optional<double> pendingNamedScrollingColumnExtent;
      std::optional<LayoutMode> layoutModeOverride;
      // Position relative to the full logical output. Unlike the ordinary
      // usable-area memory, this stays stable while a returning panel has not
      // recreated its exclusive zone yet.
      std::optional<std::array<double, 2>> floatingOutputPosition;
      uint64_t configGeneration = 0;
      // True while this view is still at home and only carries a clean
      // snapshot taken before foreign refugees entered its layout.
      bool layoutProtectionOnly = false;
      std::shared_ptr<const DisplacedWorkspace> workspaceOrigin;

      // A return to `origin`, with no layout slot or position of its own.
      static DisplacedHome at(std::shared_ptr<const DisplacedWorkspace> origin);
    };
    const std::optional<DisplacedHome>& displacedHome() const { return m_displacedHome; }
    void markDisplaced(DisplacedHome home) { m_displacedHome = std::move(home); }
    void clearDisplaced() { m_displacedHome.reset(); }
    // Gives a mapped window that never had a workspace one, by its rules. False when no workspace can take it.
    bool attachOrphan();
    // True when this window's extent rule sized its named scrolling column.
    bool ownsNamedScrollingColumnExtent() const { return m_ownsNamedScrollingColumnExtent; }

    void setOnActiveWorkspace(bool active);
    // A member of a tabbed column other than the one it shows. It keeps its layout slot and stays mapped and configured
    // at that size, but its frame stays disabled whatever else asks to enable it.
    void setTabHidden(bool hidden);
    // True while a live drag presentation decides the view's visibility. A workspace
    // must not show or hide a view this returns true for.
    bool dragPresentationOwnsVisibility() const;
    bool tabHidden() const { return m_tabHidden; }
    // Minimized: hidden, but keeping its workspace, floating box, stacking slot, and foreign-toplevel handles. Focusing
    // the window shows it again.
    bool minimized() const { return m_minimized; }
    // Only a mapped, unattached floating window on a workspace can be minimized; tiled, pinned, and scratchpad
    // windows cannot.
    bool minimizable() const;
    // Hide or show without checking eligibility. Hiding the focused window hands focus to a replacement.
    void setMinimized(bool minimized);
    // Minimize when eligible and not fullscreen or grabbed. True when the window is minimized afterwards.
    bool requestMinimize();
    // Orders minimized windows by when they were hidden; larger is more recent.
    uint64_t minimizeSerial() const { return m_minimizeSerial; }
    // A tile under the workspace's covering tile in Dwindle or Master. It stays drawn underneath, but IPC reports it
    // not visible and overview keyboard navigation skips it.
    void setLayoutCovered(bool covered);
    bool layoutCovered() const { return m_layoutCovered; }
    // True while nothing may show the frame: a tiled opener waiting for the arrange that places it, a hidden tab, or a
    // minimized window.
    bool presentationSuppressed() const { return m_tiledOpeningDeferred || m_tabHidden || m_minimized; }
    // Chrome carried beside the borders, its scene nodes under chromeParent(). Replacing it destroys the previous one.
    void setChromeAttachment(std::unique_ptr<ViewChromeAttachment> attachment);
    ViewChromeAttachment* chromeAttachment() const { return m_chromeAttachment.get(); }
    wlr_scene_tree* chromeParent() const { return m_contentTree; }
    // Scratchpad membership: selects the scratchpad border palette and animation event, and matches is_scratchpad.
    void setInScratchpad(bool scratchpad);
    void animateTo(int x, int y);
    void setPosition(int x, int y);
    // True once a placement has put the node somewhere; an unpositioned tile is opening and has no `from` box.
    bool positioned() const { return m_positioned; }
    // Record the authoritative layout slot origin without moving the node. An established view's workspace motion or an
    // opening lifecycle presentation carries the scene node there.
    void setLayoutTarget(int x, int y);
    // Per-frame presentation of a layout-assigned tiled slot. Remembers the unscaled logical box underneath an
    // opening popin or zoom.
    void presentTiledBox(const wlr_box& box);
    void presentTiledBox(
        const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // Present `box` carrying whatever opening inset is running: position the node, adopt the presented size, refresh
    // the derived chrome. Width and height are clamped to at least 1.
    void presentBox(const wlr_box& box);
    void presentBox(
        const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // Keep a fresh tiled opener invisible from map until the admitting arrange places it. Resuming starts a fresh
    // windows_in at that slot.
    void deferTiledOpening();
    void resumeTiledOpening();
    bool tiledOpeningDeferred() const { return m_tiledOpeningDeferred; }
    // windows_move owns this established view's box until endLayoutMotion. `direction` feeds its custom shader.
    void beginLayoutMotion(float direction);
    // Arm the resize crossfade transition while the pre-resize frame is still on screen.
    void beginResizeCrossfade();
    // Hide live rendering during a layout redraw hold while a held snapshot covers this view, preventing
    // semi-transparent surfaces from double-compositing. Keeps the frame node enabled so frame callbacks still flow.
    void setHeldSnapshotMasking(bool masked);
    // Finish at the workspace target without falling back to an older committed client buffer. If the configure that
    // supplies the target buffer is still outstanding, compositor presentation remains authoritative until it lands.
    void completeLayoutMotion(const wlr_box& target);
    void endLayoutMotion();
    // Where the frame is now in layout coordinates, mid-animation included, without the workspace slide offset. Frames
    // sit directly under trees anchored at the layout origin (a workspace tree moves only by its slide offset), so this
    // is the frame node's own position; an attached dialog's frame sits at an offset inside its parent's.
    int layoutX() const;
    int layoutY() const;
    // The authoritative layout position: where the window's slot is, not where its scene node happens to be
    // mid-animation. Workspace slides and arrange reflows move nodes without touching the animation targets, so window
    // listings that order by position must read these instead.
    int layoutTargetX() const;
    int layoutTargetY() const;
    // The box this window is headed for: the output when fullscreen, its presented slot when tiled, which is the usable
    // area when maximized to edges, else its own position at the size it is resizing to. Valid ahead of the animation
    // that carries the node there and of the client's resize, and settles a pending arrange to get there.
    wlr_box targetBox() const;
    // Track the pointer directly. Floating workspace moves also update the authoritative position; other drags keep
    // their layout target until release.
    void setDragPosition(int x, int y, bool updateTarget);
    // Keep at least clamp(size / 4, 10, 75) pixels per axis on-screen.
    void clampFloatingPosition();
    // keepTitleBarReachable of clampFloatingOrigin for this frame: the origin a floating placement must land at so
    // the window stays grabbable inside `usable`. Restores computed from remembered fractions go through here.
    FloatingPoint grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const;
    // The settle every drag ending runs, released or abandoned: clamp the last
    // position into the grabbable margin, animate there, remember it. Returns
    // where the window landed.
    FloatingPoint settleFloatingDrop(int x, int y);
    // clampFloatingPosition for a requested but uncommitted size, snapping an axis the size fills to the full-size box.
    // Animates, settling with the presented size.
    void clampFloatingPositionForSize(int width, int height);
    // Send a floating size configure; the pending request is the resize-action basis until committed.
    void requestFloatingSize(int width, int height);
    // The pending compositor request, else the committed geometry.
    std::array<int, 2> floatingSize() const;
    // The current floating size and usable output extent on one axis, as
    // {size, extent}. Detached scratchpads use their assigned output.
    std::optional<std::array<int, 2>> floatingAxisBasis(bool width) const;
    // The current floating size as a fraction of its usable output axis.
    std::optional<double> floatingFraction(bool width) const;
    // The fraction of its usable output axis a float fills at full size. The caller guarantees a usable area.
    double fullFloatingFraction(bool width) const;
    // Resize a floating view by usable-area fractions. An omitted axis keeps
    // its current pending or committed size.
    bool resizeFloatingFractions(
        const std::optional<double>& widthFraction, const std::optional<double>& heightFraction, bool animate = true
    );
    // Edge-anchored floating resize: `edges` names the moving edge and the
    // opposite one stays put, so a positive `delta` (a fraction of the usable
    // extent on that axis) grows the window until the usable extent or the
    // client's size hints stop it. A fullscreen view is left alone.
    void resizeFloatingEdge(uint32_t edges, double delta);
    // The size a float episode lands on: the remembered floating size, else the
    // last size the client acked, was configured with, or was assigned.
    std::array<int, 2> floatingRestoreSize() const;
    // The home output's usable area.
    wlr_box floatingUsableArea() const;
    // `usable` less the margin a maximized tile keeps (struts, then gap and border), so the border stays on screen.
    // A client capped below that box by its maximum size keeps the capped size, centered in it.
    wlr_box floatingMaximizedBox(const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // Opening configures use resolved rules before the view's live maximize and title-bar state is installed.
    wlr_box floatingMaximizedBox(
        const wlr_box& usable, bool maximizedToEdges, int barHeight, const ResolvedLayoutConfig* layout
    ) const;
    // The usable area inside the layout struts and the gap plus border margin; `usable` when that leaves nothing.
    wlr_box floatingMarginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // The content box of a float at full size: `usable` less that margin and the title bar.
    wlr_box floatingFullBox(const wlr_box& usable) const;
    // The box a resize action starts from: the float's target box, or the maximized one when leaving maximize-to-edges,
    // whose own box has no room for the border.
    wlr_box floatingResizeBox(const wlr_box& usable) const;
    // Put a maximized float back in the box its settings give it now, after a layout, border, strut, or usable area
    // change. Does nothing unless that box moved, so every arrange can ask.
    void refitFloatingMaximized();
    std::optional<WindowRegion> region() const { return m_region; }
    std::optional<wlr_box>
    floatingRegionBox(WindowRegion region, const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // Only creating a placement requires stacking. Restore and cleanup check canUseRegionGeometry() instead, so a
    // layout change cannot strand region state.
    bool canSetRegion(const Workspace* destination = nullptr) const;
    // A pointer drop can preserve its normal restore origin without moving the frame away from the release point.
    bool setRegion(WindowRegion region, std::optional<FloatingPoint> restoreOrigin = std::nullopt);
    // A pointer drop that maximizes a float keeps the box the window had before the drag as its restore box, the way a
    // region placement does. False when the window cannot hold a placement.
    bool setMaximizedForDrop(std::optional<FloatingPoint> restoreOrigin, bool toEdges);
    void clearRegion(bool animate = true);
    void clearRegionState(bool keepResizePhysics = false);
    void refitFloatingRegion();
    // The usable area an opening window is sized against: the target output's,
    // then its full layout box, then whatever sits under the cursor. A hotplug
    // race can leave an output with no usable area computed yet.
    wlr_box openingUsableArea(Output* targetOutput) const;
    // Record the floating position as a fraction of the current usable area,
    // so a cross-output move can land the window proportionally. No-op when tiled.
    void rememberFloatingPosition();
    // Re-anchor into the (new) workspace output's usable area. Temporary fallback placement can preserve the saved
    // fraction so a displaced view still remembers its real home geometry. No-op when tiled.
    void restoreFloatingPosition(bool rememberRestored = true);
    // Center the floating window on its output's usable area. False when not floating.
    bool centerFloating();
    // Place the floating window at an anchored position in its output's usable area. False when not floating.
    bool moveFloatingTo(const WindowPosition& position);
    // Shift the floating window by logical pixels, clamped to its output's usable area. False when not floating.
    bool moveFloatingBy(int deltaX, int deltaY);
    // Move the floating window to one edge of its output's usable area, inside the layout struts, gap and borders, and
    // keep its position on the other axis. False when not floating or already there.
    bool moveFloatingToEdge(wlr_edges edge);
    // Animate the presented size toward a layout-assigned size. Called by Workspace::arrange when it configures the
    // client, so the animation owns the presented size before the clip can report the final size.
    void beginResizeAnimation(int width, int height, bool allowFullscreen = false);
    // Apply the presentation state derived from the view's layout box `target`: fullscreen backdrop, presented size and
    // surface crop, borders, shadow and blur. Containment on the view's own output is the job of the output's clipped
    // scene roots, so nothing here depends on where the output edges are.
    void applyPresentation(const wlr_box& target);
    // Re-derive the surface clip from committed state alone (tile geometry when tiled, none otherwise), for the paths
    // that leave presentation-driven cropping behind: map, drag entry, drag drop.
    void resetSurfaceClip();
    // Keep the isolated toplevel capture scene clipped to the window's committed content bounds.
    void syncCaptureClip();
    void setFadeAlpha(float alpha);
    void cancelFadeAnimation();
    void cancelPositionAnimation();
    void snapPosition(int x, int y);
    void animateFadeTo(float toAlpha, int durationMs, const AnimationCurve& curve);
    // Fade a window in as it leaves a scratchpad for its workspace: the second half of the fade that removed it. Bound
    // to the scratchpad event even though its pad membership is already gone.
    void beginScratchpadRestoreFade(int durationMs, const AnimationCurve& curve);
    const ViewPresentation& presentation() const { return m_presentation; }
    // Size/position to the full output and drop tile clips (exclusive zones do not apply).
    void applyFullscreenLayout(bool animate = false);
    // Compositor-driven fullscreen toggle (keybind); client requests use handleRequestFullscreen.
    void toggleFullscreen();
    // Tell the client it is fullscreen while the window keeps its layout slot, so a video can fill a tile. The
    // compositor treats the window as windowed throughout; a client unfullscreen request leaves this state.
    void toggleWindowedFullscreen();
    bool windowedFullscreen() const { return m_windowedFullscreen; }
    void applyDeferredUnfullscreen();
    void setMaximizedToEdges(bool maximized, bool animate = true, bool reveal = true);
    void toggleMaximizedToEdges();
    // Compositor-driven maximize toggle (keybind). A floating window fills its
    // output's usable area and restores to the box it had before; tiled windows
    // toggle their column's full-width state.
    void toggleMaximized();
    // Shared target policy for client maximize, title bars, and pointer gestures.
    // Tiled and stacking windows honor client_maximize; other floats use normal
    // maximize. The caller supplies the direction for toggles.
    void setMaximizedLikeClientRequest(bool maximized);
    // Restore a floating maximized window to its saved box before a pointer
    // move takes ownership of its position.
    void restoreMaximizedForMove();
    // Leave maximized or edges-maximized state without restoring the pre-maximize
    // box: the caller assigns its own size next. Floating windows only; tiled
    // windows clear their full-width state through the layout.
    void dropMaximizedForResize();
    // Detach from the scrolling layout (float) or re-insert as a tiled column.
    // `Detached` re-tiles without inserting into the layout, for a caller that
    // places the window itself (an interactive drag drops it at its own target).
    enum class TilePlacement : uint8_t { Layout, Detached };
    void setFloating(bool floating, bool focus = true, TilePlacement placement = TilePlacement::Layout);
    void toggleFloating(bool focus = true);
    void floatForStackingLayout();
    void adoptStackingLayoutFloat();
    void togglePinned();
    // Restore the global pinned scene layer after temporary drag reparenting.
    void restorePinnedSceneParent();
    // Apply the pinned state: reparent to the global pinned layer, resync presentation, and notify the overview.
    void applyPinnedState();
    // Enable/disable the view's frame, and its shadow when a tile has lent it to the workspace.
    void setNodeEnabled(bool enabled);
    void raiseToTop();
    // Ends with the result of raiseToTop() on each view in turn, the last on top, without passing a frame above one it
    // ends below.
    static void raiseInOrder(std::span<View* const> views);
    // The only way to move the frame to another tree: a tile's shadow joins the workspace's tile shadow layer, and
    // any other window's shadow stays in the frame.
    void setSceneParent(wlr_scene_tree* parent);
    // Advances this view's animations; returns true while any is still running.
    AnimationPhase animationPhase() const override { return AnimationPhase::Views; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const Output* output) const override;
    // Push the current output's scale to every surface of this toplevel (fractional-scale + preferred buffer scale,
    // popups included). Scale-aware clients size and map pointer coordinates by this, so it must follow the view across
    // outputs and track scale changes.
    void notifyOutputScale();

  private:
    void placementFactsChanged() const {
      if (m_workspace != nullptr && s_placementObserver != nullptr) {
        s_placementObserver(*m_workspace);
      }
    }
    inline static PlacementObserver s_placementObserver = nullptr;
    // `withShadow` copies the shadow. `resolvedWorkspace` is the workspace `handleUnmap` resolved before an attached
    // dialog loses its link; null falls back to this view's own workspace.
    CloseSnapshotId
    captureSnapshot(CloseSnapshotOverrides overrides, bool withShadow, Workspace* resolvedWorkspace = nullptr);
    friend class Activation;
    friend class Cursor;
    friend class ScratchpadManager;
    friend class Output;
    friend class Server;
    friend class Popup;
    // Size and place a maximized float in `box`, sliding there when `animate`, and remember it as its maximized box.
    void placeFloatingMaximized(const wlr_box& box, bool animate);
    friend class Overview;
    friend class Workspace;
    friend class XwaylandWindow;

    bool canUseRegionGeometry() const;

    // Move the frame, and a lent shadow with it.
    void setScenePosition(
        double x, double y, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    void syncFractionalPresentation();
    // Shared by both constructors once the role pointer is set.
    void initCommon();
    // Role mechanism behind the opening and configure paths.
    bool requestedFullscreen() const;
    bool requestedMaximized() const;
    // Send a size configure and return its serial; X11 configures carry none and return 0.
    uint32_t configureSize(int width, int height);
    // Take a size the client chose as the scheduled one, without sending a configure.
    void adoptScheduledSize(int width, int height);
    bool configureSettled(uint32_t serial) const;
    // Retire the floating size request once the client has answered it.
    [[nodiscard]] bool retireFloatingSizeRequest();
    bool roleInitialized() const;
    bool openingConfigurePending() const;
    // Resend the current role state, answering a client request the compositor declined.
    void reassertRoleState();
    void setTiledState(uint32_t edges);
    bool shellParentRequested() const;
    bool positionedXwaylandUtility() const;
    void updateUtilityOffset(const wlr_xwayland_surface_configure_event* request = nullptr);
    // A window without a parent or dialog-like X11 window type opens tiled unless it has a fixed size and does not
    // request fullscreen.
    bool looksTiled() const;
    // X11 windows are positioned by the compositor: the X server must know where the window is on screen, because
    // override-redirect menus place themselves relative to it. Deduplicated, so animation frames cost nothing.
    void sendXwaylandConfigure(int width, int height);
    void syncXwaylandConfigure();
    // How the X11 window's output maps into X coordinates.
    XwaylandRegion xwaylandRegion() const;
    // The client's shadow margins, or none while either fullscreen mode is on or when they do not fit the surface.
    XwaylandFrameExtents xwaylandFrameExtents() const;
    void placeAtXwaylandPosition();
    // Draws the X11 window's surface at `scale` X pixels per layout unit.
    void applyXwaylandScale(double scale);
    // Reproject the X11 bounding shape after a buffer crop, scale, commit, or ShapeNotify.
    void syncXwaylandShape();
    // Apply the client's _NET_WM_WINDOW_OPACITY to the surface and window-capture trees.
    void syncXwaylandOpacity();
    // Re-read the size of the X11 window's _NET_WM_ICON and announce a set or cleared icon to observers.
    void syncXwaylandIcon();
    // An X11 length in layout units, rounded as the scene rounds the drawn surface.
    int xToLayoutLength(int length) const;
    void handleXwaylandRequestConfigure(const wlr_xwayland_surface_configure_event* event);
    void handleXwaylandRequestActivate();
    void handleXwaylandSetHints();
    void handleXwaylandRequestDemandsAttention();
    // WM_HINTS urgency or _NET_WM_STATE_DEMANDS_ATTENTION.
    bool xwaylandWantsAttention() const;
    static void onXwaylandRequestConfigure(wl_listener* listener, void* data);
    static void onXwaylandRequestActivate(wl_listener* listener, void* data);
    static void onXwaylandSetHints(wl_listener* listener, void* data);
    static void onXwaylandRequestDemandsAttention(wl_listener* listener, void* data);
    static void onXwaylandShapeChanged(wl_listener* listener, void* data);
    static void onXwaylandFrameExtentsChanged(wl_listener* listener, void* data);
    void handleXwaylandFrameExtentsChanged();
    static void onXwaylandSetOpacity(wl_listener* listener, void* data);
    static void onXwaylandSetIcon(wl_listener* listener, void* data);
    // Lend the shadow to the workspace's tile shadow layer while the frame is in the tiled layer, or take it back.
    void syncShadowPool();

    enum class FullscreenExitLayout {
      Immediate,
      DeferToCaller,
    };

    struct ViewSurfaceWatch {
      View* view = nullptr;
      wlr_surface* surface = nullptr;
      wlr_subsurface* subsurface = nullptr;
      ContentType contentType = ContentType::None;
      wl_listener commit{};
      wl_listener newSubsurface{};
      wl_listener subsurfaceDestroy{};
      wl_listener destroy{};
    };

    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static int onLaunchPlacementTimeout(void* data);
    static void onRootSurfaceDestroy(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onConfigure(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onRequestMove(wl_listener* listener, void* data);
    static void onRequestResize(wl_listener* listener, void* data);
    static void onRequestMaximize(wl_listener* listener, void* data);
    static void onRequestMinimize(wl_listener* listener, void* data);
    static void onAcceptClientMaximizeRequests(void* data);
    static void onEffectSelectionIdle(void* data);
    static void onRequestFullscreen(wl_listener* listener, void* data);
    static void onSetParent(wl_listener* listener, void* data);
    static void onDialogSetModal(wl_listener* listener, void* data);
    static void onDialogDestroy(wl_listener* listener, void* data);
    static void onSetTitle(wl_listener* listener, void* data);
    static void onSetAppId(wl_listener* listener, void* data);
    static void onForeignActivate(wl_listener* listener, void* data);
    static void onForeignClose(wl_listener* listener, void* data);
    static void onForeignMinimize(wl_listener* listener, void* data);
    static void onForeignSetRectangle(wl_listener* listener, void* data);
    static void onForeignDestroy(wl_listener* listener, void* data);
    static void onMinimizeSurfaceDestroy(wl_listener* listener, void* data);
    static void onExtForeignDestroy(wl_listener* listener, void* data);
    static void onViewSurfaceCommit(wl_listener* listener, void* data);
    static void onViewSurfaceNewSubsurface(wl_listener* listener, void* data);
    static void onViewSubsurfaceDestroy(wl_listener* listener, void* data);
    static void onViewSurfaceDestroy(wl_listener* listener, void* data);

    static void onCaptureSourceDestroy(wl_listener* listener, void* data);
    static void onCaptureClientDestroy(wl_listener* listener, void* data);
    static void onCaptureScaleClientDestroy(wl_listener* listener, void* data);
    void handleMap();
    void handleUnmap(bool animateClose = true);
    void handleCommit(bool reconfigureOpeningState = false);
    // Stages an xdg-toplevel-icon-v1 update; takes effect on the next wl_surface.commit.
    void setXdgToplevelIcon(wlr_xdg_toplevel_icon_v1* icon);
    void applyPendingXdgToplevelIcon();
    void notifyIconChanged();
    void setXdgTag(std::string_view tag);
    void syncContentType(wlr_surface* committedSurface = nullptr);
    void handleRequestMove(void* data);
    void handleRequestResize(void* data);
    void handleRequestMaximize();
    void handleRequestMinimize(void* data);
    void setMaximized(bool maximized, bool animate = true);
    void handleRequestFullscreen();
    Output* requestedFullscreenOutput() const;
    void recordOpeningParentRequest(bool parentRequested);
    bool openingParented() const;
    void handleSetParent();
    void setFullscreen(
        bool fullscreen, FullscreenExitLayout exitLayout = FullscreenExitLayout::Immediate, bool reveal = true
    );
    void handleSetTitle();
    void handleSetAppId();
    void handleForeignActivate();
    void handleForeignClose();
    void handleForeignMinimize(void* data);
    // Drop the minimized state of a window that can no longer be minimized, and offer the client and the title bar
    // minimize only while it can be.
    void syncMinimizeEligibility();
    void handleForeignSetRectangle(void* data);
    void handleForeignDestroy();
    void clearMinimizeRectangle();
    void handleExtForeignDestroy();
    void clearCaptureSources();
    void updateBorderGeometry();
    void updateBorderGeometry(int contentWidth, int contentHeight);
    ClientSize chromeContentSize() const;
    // Lay the chrome attachment out around content of that size, which is remembered for later relayouts.
    void layoutChromeAttachment(int contentWidth, int contentHeight);
    float chromeAlpha() const { return (fadeComposited() ? 1.0F : m_fadeAlpha) * m_dragOpacity * m_overviewOpacity; }
    void applyCornerRadius();
    void reloadBackdropColor() { m_presentation.reloadBackdropColor(); }
    void refreshConfigChrome();
    void updateBlur();
    void updateBlur(int contentWidth, int contentHeight);
    // Picks up a committed ext_background_effect_v1 request for the root surface. Subsurfaces keep their own owners,
    // and popups have theirs, so only the root surface is tracked here.
    void syncClientBlur(wlr_surface* surface);
    SurfaceBlurOptions blurOptions() const;
    float blurAlpha() const;
    // Blur alpha that also counts a client's ext_background_effect_v1 request, which opts in without a rule.
    float surfaceBlurAlpha() const;
    SurfaceBlurOptions popupBlurOptions() const { return m_decoration.popupBlurOptions(); }
    void updateShadow();
    void updateShadow(int contentWidth, int contentHeight);
    // Show the borders and refresh everything derived from them. The four steps are always wanted together: a ring that
    // exists but was never given a geometry draws at 0x0, and the surface radius and effects follow the ring.
    void showDecorations(bool enabled);
    // Record the dimensions currently rendered by the scene. Client geometry can lag a layout configure, so
    // presentation consumers must not infer their size independently from the committed geometry.
    void trackPresentedSize(int width, int height);
    // Re-apply compositor-owned opacity to surface buffers. With opaque_fullscreen, fullscreen bypasses window-rule
    // opacity, while fades, drag opacity, and client-provided alpha remain active.
    float effectiveOpacity() const;
    float xwaylandOpacity() const;
    float surfaceOpacity() const;
    // A fullscreen window in this state hides everything behind it: it draws over the backdrop and skips blur. Without
    // opaque_fullscreen, rule opacity below 1, client alpha below 1, or an opaque region short of the window geometry
    // lets the desktop show through instead.
    bool fullscreenOpaque() const;
    // The lifecycle fade runs through a whole-window shader, so buffers and borders stay opaque under it.
    bool fadeComposited() const;
    // The event the fade binds and eases with: the pad's while the view belongs to one, the lifecycle's otherwise, or
    // the one a scratchpad restore set for the fade it is running.
    AnimationEvent fadeEvent() const;
    void applyEffectiveOpacity();
    void applyOpacityTarget(double target);
    void watchViewSurfaceTree(wlr_surface* root, wlr_subsurface* attachment = nullptr);
    void watchViewSurface(wlr_surface* surface, wlr_subsurface* attachment);
    void clearViewSurfaceWatches();
    // `resolvedWorkspace` is the workspace the closing window was drawn in, resolved before an attached dialog loses
    // its link; null falls back to this view's own.
    [[nodiscard]] CloseSnapshotId beginCloseAnimation(Workspace* resolvedWorkspace);
    // A frozen copy of this view's content and border, held over it until Server::releaseCloseSnapshot. The live view
    // stays under it at the same box and keeps drawing its own shadow, so the copy takes none.
    [[nodiscard]] CloseSnapshotId captureHeldSnapshot();
    void applyPresentedSize();
    // Refresh presentation through whichever owner currently holds the view.
    // Scratchpads are detached from workspaces but still need animated crop
    // and chrome updates.
    void syncOwnedPresentation();
    // Presentation for a window held by an interactive move: derived from the
    // presented size at the node's current position, so a drag that changes the
    // window's target size keeps its chrome and crop while the layout stays out
    // of it.
    void applyDragPresentation();
    // Scale-then-crop presentation of the primary buffer during a size
    // animation; surfaceClip is the visible presented region in surface coords.
    void applyPresentedCrop(const wlr_box& content, const wlr_box& surfaceClip);
    // Undo applyPresentedCrop/size-anim buffer state when the animation ends.
    void resetPresentedSurface();
    // Refresh a finished/cancelled resize, retaining layout and pending floating frame ownership.
    void finishSizeAnimation();
    bool sizeAnimating() const {
      return m_presentation.animating()
          || m_layoutMotion
          || tiledOpeningActive()
          || fullscreenOpeningActive()
          || openingInsetActive();
    }
    bool layoutPresentationOwned() const { return sizeAnimating() || m_layoutPresentationHeld; }
    void requestTiledSize(int width, int height);
    [[nodiscard]] bool settleTiledSizeRequest();
    // A layout size configure the client has not yet answered with a commit at that size.
    bool tiledSizeRequestPending() const { return m_tiledSizeRequest.has_value(); }
    // While windows_in owns a freshly admitted tiled view, presentation follows its final layout slot rather than the
    // client's possibly stale committed geometry. A later arrange can move its cached logical box independently.
    bool tiledOpeningActive() const;
    // The same for a window that opens fullscreen: the layout owns the output box it rests in, windows_in owns the
    // scaled box it is presented at until the fade ends.
    bool fullscreenOpeningActive() const;
    // A floating window that opens with an inset scales from the box it rests in at the size its client last drew, so
    // a client that resizes itself while opening grows toward its new size instead of being squeezed into the old one.
    bool floatingOpeningActive() const;
    wlr_fbox floatingOpeningBox() const;
    // A built-in popin, zoom, or slide open offsets the presented box inside the box the layout assigned it, until
    // the fade that drives it reaches rest.
    bool openingInsetPending() const { return m_openingScale < 1.0 || m_openingSlide != 0; }
    bool openingInsetActive() const {
      return (openingInsetPending() && (tiledOpeningActive() || fullscreenOpeningActive() || floatingOpeningActive()))
          || minimizeInsetActive();
    }
    // A minimize or restore fade also insets a floating window: its presented box collapses into the rectangle a shell
    // set for it, else toward the bottom center of its usable area, while its layout position stays where it rests.
    bool minimizeInsetActive() const { return m_minimizeFade && !m_tiled && !layoutFullscreen(); }
    bool usesMinimizeTarget() const;
    float minimizeAlpha(float progress) const;
    wlr_fbox minimizeTargetBox(wlr_fbox box, double progress);
    // `box` with that inset applied, else `box` itself. Both extents are at least 1.
    wlr_fbox openingInsetBox(const wlr_fbox& box);
    // The output box a fullscreen view rests in, carrying the scrolling column offset its workspace applies.
    wlr_box fullscreenLayoutBox() const;
    // Position the node at `box` with any opening inset applied and adopt that presented size, without refreshing the
    // chrome derived from it.
    void placePresentedBox(const wlr_box& box);
    void placePresentedBox(
        const wlr_fbox& box, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // Last fractional tiled box before the opening inset. A retarget starts here
    // while windows_in can retain its independent lifecycle effect.
    std::optional<wlr_fbox> tiledMotionPresentationBox() const;
    // Drop the opening inset and put the node back on its resting origin; the caller settles the presented size.
    void dropOpeningInset();
    // The rectangle a shell set for this window, in layout coordinates, while its layer surface is mapped on the
    // window's output.
    std::optional<wlr_box> minimizeRectangle() const;
    // Fade toward the current minimized state from wherever the window is drawn; the node stays enabled until a
    // minimize lands.
    void beginMinimizeFade();
    // Stop a minimize or restore fade at rest: hidden if minimized, otherwise fully shown in its resting box.
    void endMinimizeFade();
    // True while the border ring exists and is showing. Fullscreen keeps the
    // tree but disables it, so the pointer alone does not answer this.
    bool decorated() const;
    // Border thickness actually being drawn, 0 when undecorated. Follows the window's own border_width rule when it
    // sets one, the global appearance.border_width otherwise.
    int borderInset() const;
    // Radius to round the surface itself by: a fullscreen window is square even
    // though its borders are only hidden, not destroyed.
    int surfaceRadius() const;
    int tuckedSurfaceRadius() const;
    int opaqueBorderInset() const;
    // True while an interactive grab owns this view's size, so the layout must
    // not animate it (the drag tracks the pointer 1:1).
    bool sizeGrabActive() const;
    // True while that grab is a resize, which drives the size from the pointer
    // itself. A move grab does not: it may retarget the size once, and the
    // presented size animates there like any other size change.
    bool sizeGrabTracksPointer() const;
    // A pointer resize, and the final request it flushes on release until the client answers, shows the client's frame
    // as drawn: never scaled, cropped 1:1 to a smaller tile, with the opposite edges of a float held in place.
    bool presentsCommittedSize() const;
    // Cursor owns when a drag starts and ends; View owns the scene invariants
    // for the temporary global presentation and its resting presentation.
    void enterDragPresentation(bool preservePendingSize = false);
    void setDragHintVisible(bool visible);
    void restoreHomePresentation();
    // Drag physics follows the pointer grab: the grabbed point in frame-local coordinates, then pointer deltas. The
    // sheet keeps settling after the release. False when the sheet did not take the grab (physics off, or nothing
    // drawn); the drag then makes none of the calls below.
    [[nodiscard]] bool beginDragPhysics(double localX, double localY);
    void beginResizePhysics(uint32_t edges);
    // The grabbed point moved within the frame (a retarget resized the window under the pointer).
    void setDragPhysicsGrab(double localX, double localY);
    void moveDragPhysics(double dx, double dy);
    void endDragPhysics();
    // True while the physics sheet is displaced from its resting box: grabbed,
    // or still settling after the release.
    bool dragSheetDisplaced() const;
    // True while the drag tree actively presents this view: held by the cursor,
    // or still displaced after the release. Resting under the drag tree once the
    // spring settles is not presentation.
    bool dragPresented() const;
    // The release's say over where the view rests: the window closes when the
    // release handler ends, flush lands the wait immediately.
    void closeReleaseRehomeWindow();
    void flushReleaseRehome();
    // True while another view rests under the drag tree.
    bool dragTreeOccupied() const;
    void endResizePhysics();
    DragPhysics::Tuning dragTuning() const;
    bool dragPhysicsEnabled() const;
    void resetDragPhysics();
    void wakeDragPhysics(bool wasActive);
    void resetResizePhysics();
    void clearPointerResizeSettling();
    // Refits the sheet to the content tree's drawn bounds when they changed, or when the grab moved.
    void fitDragPhysics(bool grabMoved);
    // Refits an active resize sheet and feeds the committed size change since the previous step.
    void stepResizePhysics();
    struct DragFit {
      wlr_box bounds;
      std::array<float, 2> grab;
    };
    // The content tree's drawn bounds; empty when the tree draws nothing.
    std::optional<wlr_box> dragPhysicsBounds() const;
    // The content tree's drawn bounds and the grab as fractions of them; empty when the tree draws nothing.
    std::optional<DragFit> dragPhysicsFit() const;
    // The drag slot's expand: the sheet's displacement bound plus a filtering margin.
    int dragPhysicsExpand() const;
    // True when the drag slot's drawn box reaches `output`.
    bool dragPhysicsOn(const Output* output) const;
    // Kick the owning output so an animation started outside a frame gets ticked.
    void scheduleFrame();
    void cancelSizeAnimation();
    void updateFullscreenPresentation(int width, int height, bool centerDrawn = false, uint32_t endEdges = 0);
    // The tile edges an edge drag keeps the client's last frame against: those opposite a start edge that moved.
    uint32_t edgeDragEndEdges(const wlr_box& target);
    // Apply subsurface clip to the toplevel surface only, not xdg popup children.
    void setSurfaceTreeClip(const wlr_box* clip);
    void unconstrainPopup(wlr_xdg_popup* popup);
    // Keep floats visually at the last requested size while client geometry lags.
    void syncFloatingSurfaceClip();
    void beginFloatingResize(uint32_t edges);
    void resizeFloating(int width, int height);
    void finishFloatingResize();
    void sendFloatingSize(int width, int height);
    void commitFloatingSize();
    void clearFloatingSizeRequest();
    bool openingAnimationActive() const;
    void releaseOpeningPresentation(bool completed = false, bool pointerTakeover = false);
    void syncFloatingResizePosition();
    void adoptFloatingClientSize();
    // Where `origin` has to move to satisfy the clamp, or nullopt if it already does. `resize` selects
    // clampFloatingOriginForResize over clampFloatingOrigin.
    std::optional<FloatingPoint> floatingClampTarget(FloatingPoint origin, int width, int height, bool resize);
    std::array<int, 2> floatingRuleSize(const ResolvedWindowRule& rule, const wlr_box& usable) const;
    std::optional<FloatingPoint> getFloatingPosition(
        const wlr_box usable, const std::optional<WindowPosition>& position = std::nullopt,
        const std::optional<std::array<int, 2>> size = std::nullopt
    );
    void placeInUsableArea(
        const std::optional<WindowPosition>& position = std::nullopt,
        std::optional<std::array<int, 2>> placementSize = std::nullopt,
        std::optional<NewFloatingPlacement> policy = std::nullopt
    );
    // The output box a fullscreen window covers: its workspace's output, else the one under it.
    wlr_box fullscreenArea() const;
    void setPinned(bool pinned, bool focus);
    View* transientParent() const;
    // Resolve the declared parent, role and attachment rules together.
    bool wantsAttach();
    void reconcileAttachment();
    // Re-check the dialogs this window parents, whose `attach_to_parent` can come from this window's rules.
    void reconcileDialogAttachments();
    // Leave whatever placement this view has, then hang its frame in `parent`'s attachment tree.
    void attach(View* parent);
    // Leave the parent and become an ordinary float where the dialog showed.
    void detach();
    enum class UnlinkCoords : std::uint8_t { WorkspaceLocal, Presented };

    // Remove this view from its parent's attachments, keeping the frame where it shows, and return the old parent.
    View* unlinkAttachment(UnlinkCoords coords = UnlinkCoords::WorkspaceLocal);
    // This view is going away: hand its attachments to its own parent, or let them go as floats.
    void releaseAttachments();
    // Centre dialogs and preserve client offsets for tools.
    void layoutAttachments();
    // Fade the shade in while a dialog is attached and out once none is; animation.dialogs times it.
    void retargetModalShade();
    void syncModalShade();
    // Head the unfocused shade for the current focus, fading it on a focus change and snapping it otherwise;
    // animation.dim_unfocused times it.
    void retargetFocusShade(bool focusChanged);
    void syncFocusShade();
    void releaseDialog();
    [[nodiscard]] bool inheritScratchpadFromParent(bool restoreTiled);
    // Re-homes this node under the tree its transient parent now lives in. Returns true when the move changed the
    // view's presentation tree, so the caller re-homes the subtree and collapses the drag elevation.
    bool syncTransientSceneParent();
    // The one reparent policy: waits out a displaced sheet, moves the node with its shadow and X11 state, and returns
    // whether the move entered or left a presentation tree (the drag tree or a pinned root), so the caller re-homes
    // the transient subtree. The caller owns that subtree.
    bool applySceneParent(wlr_scene_tree* parent);
    // True while this node rests under the server's pinned tree, which every output's pinned root hangs from.
    bool underPinnedRoot() const;
    // The parent whose landing or unpin re-homes this view: the transient parent when the chain holds, else the
    // declared parent while a drag or pinned presentation carries it across a workspace change.
    View* rehomeParent() const;
    // Lowers the drag tree under its icons once no drag-presented view is left in it.
    void demoteDragTreeIfIdle();
    // Appends the frames a raise of this transient tree lifts, in the order it lifts them.
    void collectTransientTree(std::vector<wlr_scene_node*>& frames);
    // The one transient walk: re-homes each node, and appends it when `frames` is given. An attached dialog's subtree
    // is skipped, because its parent's own frame already carries it.
    void walkTransientTree(std::vector<wlr_scene_node*>* frames, int depth);
    void updateForeignIdentity();
    void updateForeignState();
    void enterForeignOutput();
    void enterForeignOutput(Output* output);
    void leaveForeignOutput();
    bool assignLaunchOrigin(
        std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
        std::string_view scratchpad, bool floating
    );
    bool consumeLaunchActivation(std::string_view token);
    bool cancelLaunchOrigin(std::string_view token);
    void clearLaunchPlacement(bool reconcile, bool clearToken);
    void applyWindowRules();
    void applyOpeningColumnExtent(const ResolvedWindowRule& rule);
    bool attachToAvailableWorkspace(const ResolvedWindowRule& rule, LayoutAttachOrigin origin);
    // `resolved` lets a caller that already resolved the rules pass them in, avoiding a second regex pass. `present`
    // redraws the window at its layout slot; a caller about to arrange passes false, so that the motion starts from the
    // box on screen.
    void applyDynamicRules(const ResolvedWindowRule* resolved = nullptr, bool present = true);
    void updateBorderColor(bool focusChanged);
    void applyBorderColors();
    void refreshStartupRuleEffects();
    // Applies or undoes the alone size effect after the workspace's tiled set changes.
    bool notifyAloneStateChanged();
    // Resolves the rules with `alone` forced, so the alone effect can compare both outcomes, and so the opening paths
    // can read the alone rules before the view is in the layout. `output` selects what `match.output` tests; null
    // resolves against the window's current output.
    ResolvedWindowRule resolveRulesWithAlone(bool alone, const Output* output = nullptr) const;
    // Opening rules resolved against the output the window is about to open on. Placement rules pick that output
    // and `match.output` rules pick the placement, so resolution iterates until the prediction settles.
    ResolvedWindowRule resolveRulesForOpening(WindowRuleState state) const;
    // The output the placement rules in `rule` would open this window on, mirroring the map-time attach order.
    Output* predictedRuleOutput(const ResolvedWindowRule& rule) const;
    Output* preferredOpeningOutput(const ResolvedWindowRule& rule) const;
    // The identity `match.output` tests: `output`, or the window's current output when null.
    std::optional<OutputIdentity> ruleOutputIdentity(const Output* output = nullptr) const;
    ResolvedWindowRule aloneRuleDiff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other) const;
    bool applyAloneRuleEffects(const ResolvedWindowRule& delta);
    void revertAloneRuleEffects();
    // Releases a maximize or scrolling extent this window owns on a shared column before it leaves the layout.
    void releaseColumnWideAloneEffect();
    // Hands the state the opening configure seeded from the alone rules to the alone effect, or drops it when the
    // window did not open alone after all.
    void settleOpeningAloneState();
    // Adopts a named scrolling column that only the alone rules select, before the opening attach looks for it.
    void registerOpeningAloneColumn();
    // Re-applies dynamic effects after a float, pin, scratchpad, or alone transition, because those states select
    // rules. A transition that also moved focus has already refreshed them, so this is a no-op there. Also keeps the
    // minimized state and the client's minimize capability in line with the new state. `present` as in
    // applyDynamicRules.
    void refreshStateRuleEffects(bool present = true);
    // The live window state the `match.is_*` selectors test.
    WindowRuleState ruleState() const;
    // Window rules, resolved at most once per (config, app-id, titles, XDG tag, content type, window state).
    // Resolution runs every rule's regexes, and it is reached on focus changes and on every identity change; a
    // terminal that retitles per command would otherwise pay the whole rule set on each one. Window state is part of
    // the key because `match.is_focused` and its siblings make it a matching criterion, not just a consumer of the
    // result.
    const ResolvedWindowRule& resolvedRules();

    // [animation] event settings for this window's own transitions, with matching rule overrides merged over the
    // global values. Reflow and other multi-window timelines keep global timing, so these never affect another window.
    Config::Animation::WindowsIn windowsInAnimation();
    std::optional<CloseSnapshotOverrides> windowsOutAnimation();
    Config::Animation::WindowsMove windowsMoveAnimation();
    Config::Animation::WindowsResize windowsResizeAnimation();
    Config::Animation::WindowsOpacity windowsOpacityAnimation();
    Config::Animation::Border borderAnimation();
    Config::Animation::DimUnfocused dimUnfocusedAnimation();
    // The animation preset a rule selects for `event`'s slot, or null when the rule leaves it to [animation]; "" clears
    // the global selection. Resolved per call, never cached.
    const std::string* animationEffectOverride(AnimationEvent event);

    // Cache for resolvedRules(); m_rulesGeneration 0 means never resolved.
    ResolvedWindowRule m_rules;
    uint64_t m_rulesGeneration = 0;
    std::optional<std::string> m_rulesAppId;
    std::optional<std::string> m_rulesTitle;
    std::optional<std::string> m_rulesInitialTitle;
    std::optional<std::string> m_rulesXdgTag;
    ContentType m_rulesContentType = ContentType::None;
    WindowRuleState m_rulesState;
    // `match.output` resolves against the window's output, so it is part of the resolution key too.
    Output* m_rulesOutput = nullptr;
    // The state applyDynamicRules last applied effects for. Any resolvedRules() caller refreshes the cache above, so
    // only this tells a transition whether the effects on screen still match the window's state.
    WindowRuleState m_appliedRuleState;
    Output* m_appliedRuleOutput = nullptr;
    // Alone effects: one of the four size effects applies while the window is alone, and the window remembers which
    // one to undo once it is not alone anymore.
    bool m_aloneEffectsActive = false;
    enum class AloneAction {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
      Width,
    };
    AloneAction m_aloneAction = AloneAction::None;
    ResolvedWindowRule m_lastAloneDelta;
    std::optional<double> m_aloneSavedWidthFrac;
    // What the opening configure seeded from an alone-only rule, so map can hand that state to the alone effect and
    // drop it if the window does not end up alone (or, for the two output-covering states, sole in its column).
    enum class AloneSeed : uint8_t {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
    };
    AloneSeed m_aloneOpeningSeed = AloneSeed::None;
    // Latest settled opening rules, plus every earlier resolution considered. The history keeps an earlier one-shot
    // value from replaying when independent identity signals temporarily remove and then restore it.
    ResolvedWindowRule m_initialRules;
    // Rule dimensions sent in the opening floating configure; zero leaves that axis to the client.
    std::array<int, 2> m_openingFloatingRuleSize{};
    std::vector<ResolvedWindowRule> m_initialRuleHistory;
    WindowRuleState m_initialRuleState;
    std::optional<std::string> m_initialRulesAppId;
    std::optional<std::string> m_initialRulesTitle;
    std::optional<std::string> m_initialRulesXdgTag;
    ContentType m_initialRulesContentType = ContentType::None;
    std::optional<std::string> m_namedScrollingColumnName;
    std::optional<int> m_namedScrollingColumnOrder;
    // True for the member that created its current named scrolling column.
    // Its own late width rule still applies after peers have joined.
    bool m_ownsNamedScrollingColumnExtent = false;
    // The display the column this window opens in takes, from its opening rules.
    std::optional<ColumnDisplay> m_ruleColumnDisplay;

    Server* m_server = nullptr;
    wlr_xdg_toplevel* m_toplevel = nullptr;
    wlr_xwayland_surface* m_xsurface = nullptr;
    // The state last sent to an X11 window, which has no configure acknowledgement to read it back from.
    struct {
      bool fullscreen = false;
      bool maximized = false;
      bool activated = false;
    } m_xState;
    // The X11 window geometry last configured, in X coordinates.
    struct {
      int x = INT_MIN;
      int y = INT_MIN;
      int width = 0;
      int height = 0;
    } m_xConfigured;
    double m_xScale = 1.0;
    // Keep the requested offset even when an output edge constrains the tool.
    FloatingPoint m_xUtilityOffset;
    // The size the compositor wants an X11 window at (0 = the client's own), the counterpart of xdg's scheduled size.
    ClientSize m_xScheduled;
    // The size the client last asked for, in X pixels; the size it was created with until it asks.
    ClientSize m_xRequested;
    // The size of the emulated RandR mode a fullscreen X11 window switched to, in X pixels, while it fills the output
    // that way.
    std::optional<ClientSize> m_xFullscreenSize;
    // One delivered configure. FloatingGeometry keeps the latest desired size.
    std::optional<FloatingSizeConfigure> m_floatingSizeConfigure;
    bool m_deferXwaylandConfigure = false;
    bool m_xwaylandResizeConfigurePending = false;
    bool m_pointerResizeSettling = false;
    // The tile box when the current edge drag first presented it.
    std::optional<wlr_box> m_edgeDragStart;
    // applyPresentedCrop programmed the buffer; the surface clip alone no longer describes it.
    bool m_presentedCropActive = false;
    std::optional<std::string> m_xdgTag;
    // Copied at creation: the context is gone before a disconnecting client's windows unmap, while rules such as
    // block_capture must still cover the close animation. Pinned by rule/sandbox_engine.
    std::optional<std::string> m_sandboxEngine;
    std::optional<std::string> m_initialTitle;
    wlr_xdg_toplevel_icon_v1* m_xdgIcon = nullptr;
    wlr_xdg_toplevel_icon_v1* m_pendingXdgIcon = nullptr;
    bool m_hasPendingXdgIcon = false;
    std::string m_iconName;
    uint64_t m_iconSerial = 0;
    std::optional<WmIconSize> m_xwaylandIconSize;
    ContentType m_contentType = ContentType::None;
    wlr_scene_tree* m_sceneTree = nullptr;
    wlr_scene_tree* m_contentTree = nullptr;
    // The last child of the frame, so attached dialogs draw above everything else of this window.
    wlr_scene_tree* m_attachmentTree = nullptr;
    // Shades this window while a dialog is attached: above its content and borders, below the attachment tree.
    wlr_scene_rect* m_modalShade = nullptr;
    // 0 to 1 of animation.dialogs.dim.
    AnimatedValue m_modalShadeAlpha{0.0};
    // Darkens the client content while unfocused: directly above the root surface tree in the content tree, so it
    // travels with content effects while popups, borders, and the title bar stay above it.
    wlr_scene_rect* m_focusShade = nullptr;
    // A separate scene containing only client-owned surfaces. Window capture
    // must never sample the composited desktop behind translucent content.
    wlr_scene* m_captureScene = nullptr;
    ViewDecoration m_decoration;
    std::unique_ptr<ViewChromeAttachment> m_chromeAttachment;
    std::unique_ptr<SsdFrame> m_ssdFrame;
    wlr_xdg_toplevel_decoration_v1* m_xdgDecoration = nullptr;
    std::optional<bool> m_xdgDecorationPreference;
    std::optional<bool> m_legacyDecorationPreference;
    std::optional<TitleBarMode> m_titleBarMode;
    bool wantsTitleBar(TitleBarMode mode) const;
    // Sends the decoration mode when it differs from the last one sent.
    void syncXdgDecorationMode(TitleBarMode mode);
    void refreshTitleBar();
    // A window rule's title_bar_buttons, which replaces [appearance.title_bar] buttons.
    std::optional<std::vector<TitleBarButton>> m_titleBarButtons;
    Config::Appearance::TitleBar m_titleBarStyle = config().appearance.titleBar;
    Config::Colors::TitleBar m_titleBarColors = config().colors.titleBar;
    // Hand the frame the configured buttons this window can use now: minimize only while it can minimize.
    void syncTitleBarButtons();
    void syncTitleBarStyle();
    void syncTitleBarColors();
    int m_chromeContentWidth = 0;
    int m_chromeContentHeight = 0;
    int m_surfaceOpaqueBorderInset = 0;
    bool m_tabHidden = false;
    bool m_layoutCovered = false;
    bool m_minimized = false;
    uint64_t m_minimizeSerial = 0;
    ViewEffects m_effects;
    ViewPresentation m_presentation;
    PositionPixelAlignment m_positionAlignmentX;
    PositionPixelAlignment m_positionAlignmentY;
    double m_fractionalX = 0;
    double m_fractionalY = 0;
    bool m_rigidPresentation = false;
    DragPhysics m_dragPhysics;
    double m_dragPhysicsMsec = 0; // animation clock at the sheet's last tick
    // The resting re-home requested while the released sheet was still
    // displaced (setSceneParent defers it); applied when the spring settles.
    wlr_scene_tree* m_pendingHomeParent = nullptr;
    // Armed for one release flow: setSceneParent absorbs the reparents the
    // release issues until closeReleaseRehomeWindow() ends the flow.
    bool m_releaseRehomeArmed = false;
    // The frame-local grab and the content tree's drawn bounds the sheet was last fitted to.
    double m_dragGrabX = 0;
    double m_dragGrabY = 0;
    wlr_box m_dragBounds{};
    // Non-zero while an interactive floating resize feeds committed size steps to the sheet.
    DragPhysics::ResizeAxes m_dragResizeAxes{};
    enum class DragPhysicsMode : uint8_t { None, Drag, Resize };
    // Originating mode of the current sheet; held until the sheet settles or resets.
    DragPhysicsMode m_dragPhysicsMode = DragPhysicsMode::None;
    bool m_dragSlotBound = false;            // the content tree carries the drag slot
    bool m_resizeCrossfadeSlotBound = false; // the surface tree carries FX_SLOT_WINDOWS_RESIZE
    bool m_heldSnapshotMasked = false;       // live content/chrome hidden while a held snapshot covers this view
    std::optional<double> m_resizeCrossfadeStartMsec;
    uint64_t m_resizeCrossfadeTransitionId = 0;
    wlr_box m_presentedBox{};
    ClientSize m_ipcContentSize;
    // Last fractional slot supplied by the workspace, before a tiled popin or zoom
    // applies its inset. Retargeting must not scale that inset a second time.
    wlr_fbox m_presentedTiledBox{};
    wlr_foreign_toplevel_handle_v1* m_foreign = nullptr;
    wlr_ext_foreign_toplevel_handle_v1* m_extForeign = nullptr;
    wlr_output* m_foreignOutput = nullptr;
    struct CaptureScaleClient {
      View* view = nullptr;
      wl_client* client = nullptr;
      float factor = 1.0F;
      bool controller = false;
      bool sourceRequested = false;
      wl_listener destroy{};
    };
    std::vector<std::unique_ptr<CaptureScaleClient>> m_captureScaleClients;
    CaptureScaleClient& captureScaleClient(wl_client* client);
    struct CaptureSource {
      View* view = nullptr;
      wl_client* client = nullptr;
      wlr_ext_image_capture_source_v1* source = nullptr;
      float factor = 1.0F;
      bool revoked = false;
      wl_listener sourceDestroy{};
      wl_listener clientDestroy{};
    };
    std::vector<std::unique_ptr<CaptureSource>> m_captureSources;
    bool m_captureBlocked = false;
    bool m_ruleCaptureBlocked = false;
    wlr_xdg_dialog_v1* m_dialog = nullptr;
    Workspace* m_workspace = nullptr;
    View* m_attachedTo = nullptr;
    std::vector<View*> m_attachments;
    std::optional<DisplacedHome> m_displacedHome;

    bool m_mapped = false;
    bool m_hasEverMapped = false;
    bool m_launchPlacementPending = false;
    std::shared_ptr<WorkspaceLaunchAnchor> m_launchWorkspace;
    std::string m_launchScratchpad;
    bool m_launchFloating = false;
    std::optional<std::string> m_launchToken;
    std::string m_inheritedActivationToken;
    std::string m_launchWorkspaceId;
    wl_event_source* m_launchPlacementTimer = nullptr;
    // The raw pre-map set_parent request. wlroots discards an unmapped target,
    // but its presence still determines the window's opening layout policy.
    bool m_openingParentRequested = false;
    // Saved client state commonly requests maximization while the surface is
    // opening. Layout policy owns that transition; later requests are valid.
    bool m_acceptClientMaximizeRequests = false;
    // With honor_restored_maximize off, suppress a restored maximize re-assert
    // only through the first root commit after the opening gate.
    bool m_consumeRestoredMaximizeRequest = false;
    wl_event_source* m_acceptClientMaximizeIdle = nullptr;
    wl_event_source* m_effectSelectionIdle = nullptr;
    // Configure serial whose acknowledgement opens the gate when one was outstanding after the map dispatch.
    std::optional<uint32_t> m_acceptClientMaximizeSerial;
    // False until the first setPosition/animateTo places the node; the initial
    // placement snaps (avoids animating from the default (0,0) world origin).
    bool m_positioned = false;
    // The workspace's layout motion currently drives the presented box.
    bool m_layoutMotion = false;
    // A completed layout motion keeps its final logical size until the client commit for that configure arrives.
    bool m_layoutPresentationHeld = false;
    struct TiledSizeRequest {
      uint32_t serial = 0;
      int width = 0;
      int height = 0;
      // The committed content and buffer size when the request went out.
      ClientSize base;
      ClientSize baseBuffer;
    };
    std::optional<TiledSizeRequest> m_tiledSizeRequest;
    float m_layoutMotionDirection = 1.0F;
    bool m_tiledOpeningDeferred = false;
    // Inset a built-in windows_in style starts an opener at, interpolated to rest by the fade: a popin or zoom scale
    // (1.0 = none) and a slide offset in logical pixels (0 = none).
    double m_openingScale = 1.0;
    int m_openingSlide = 0;
    // m_fade is driving a minimize or its restore rather than an opening.
    bool m_minimizeFade = false;
    // Where that fade collapses to; resolved once when it starts, so a panel moving meanwhile cannot make it jump.
    std::optional<wlr_box> m_minimizeTarget;
    bool m_minimizeHorizontally = false;
    // The two end spans in the current presentation box, transposed for horizontal motion.
    std::array<float, 4> m_minimizeEdges{};
    // The foreign-toplevel set_rectangle hint, relative to its surface. Null without one.
    wlr_surface* m_minimizeSurface = nullptr;
    wlr_box m_minimizeSurfaceBox{};
    wl_listener m_minimizeSurfaceDestroy{};
    bool m_tiled = false;
    // Floating because its workspace uses stacking; tiles again when moved to a tiling layout.
    bool m_floatedByStackingLayout = false;
    bool m_floatingMaximized = false;
    bool m_maximizedToEdges = false;
    bool m_restoreMaximizedToEdges = false;
    std::optional<WindowRegion> m_region;
    std::optional<wlr_box> m_regionRestoreBox;
    wlr_box m_regionBox{};
    std::optional<wlr_box> m_fullscreenRestoreBox;
    bool m_pinned = false;
    bool m_restoreTiledAfterUnpin = false;
    bool m_restorePinnedAfterFullscreen = false;
    // The toplevel's fullscreen state as of its last commit, so the commit that leaves fullscreen can be detected.
    bool m_committedFullscreen = false;
    // Set when a float toggle drops fullscreen: re-tiling restores fullscreen before the layout attach, so the client
    // never sees a transient column-sized configure. Cleared when fullscreen is left by any other path.
    bool m_refullscreenOnTile = false;
    // Set when a maximized tile leaves the layout, and by maximize toggles while it floats: re-tiling maximizes again.
    bool m_remaximizeOnTile = false;
    // Inactive client unfullscreen requests wait briefly for xdg or foreign activation. Any later client request or
    // compositor-driven fullscreen change clears the parked request.
    DeferredUnfullscreen m_deferredUnfullscreen;
    // Masks older fullscreen configures until the client commits the windowed-fullscreen exit configure.
    std::optional<uint32_t> m_windowedFullscreenExitSerial;
    // An X11 window entered through the compositor toggle stays fullscreen until another compositor action releases
    // it. This prevents Wine from immediately undoing the explicit user action with a contradictory EWMH request.
    bool m_xCompositorFullscreen = false;
    // Windowed fullscreen: the client's xdg state says fullscreen, which the fullscreen accessors hide from the layout.
    bool m_windowedFullscreen = false;
    void setWindowedFullscreen(bool windowed);
    void sendClientFullscreen(bool fullscreen);
    bool m_onActiveWorkspace = false;
    bool m_inScratchpad = false;
    bool m_urgent = false;
    bool m_activated = false;
    // nullopt means no pre-map request, false means untrusted, true means trusted. A trusted request wins if both
    // arrive before map. Window-rule policy is deliberately resolved only after the window maps.
    std::optional<bool> m_deferredActivationTrusted;
    AnimatedValue m_posX;
    AnimatedValue m_posY;
    AnimatedValue m_fade;
    bool m_customFade = false;
    // The resolved windows_in style is "slide": per-buffer alpha instead of the whole-window fade shader.
    bool m_windowsInSlide = false;
    // The built-in windows_in fade shader composites this window's open (resolved style != "slide", no custom effect).
    bool m_windowsInBuiltinFade = false;
    // True while a scratchpad restore fade runs, so the fade keeps the scratchpad event after membership is cleared.
    bool m_scratchpadRestoreFade = false;
    AnimatedColor m_borderColorAnim;
    AnimatedColor m_outerBorderColorAnim;
    // The brightness m_focusShade leaves: 1 when focused, 1 - animation.dim_unfocused.dim when unfocused.
    AnimatedValue m_focusDim{1.0};
    float m_fadeAlpha = 1.0F;
    bool m_borderFocusedState = false;
    std::optional<bool> m_deferredBorderFocus;
    // Opening identity can settle independently. The first title and first
    // non-none content type each get one chance to add one-shot rule effects.
    bool m_initialTitleRulesSettled = false;
    bool m_initialContentTypeRulesSettled = false;
    AnimatedValue m_ruleOpacity{1.0};
    std::optional<double> m_opacityOverride;
    AnimatedValue m_ruleBlur{0.0};
    bool m_backgroundRender = false;
    std::optional<int64_t> m_lastBackgroundTickMsec;
    bool m_clientBlurRequested = false;
    pixman_region32_t m_clientBlurRegion{};
    bool m_allowShortcutsInhibit = true;
    float m_dragOpacity = 1.0F;
    bool m_dragBlurLive = false;
    float m_overviewOpacity = 1.0F;
    std::vector<std::unique_ptr<ViewSurfaceWatch>> m_viewSurfaceWatches;
    std::optional<wlr_box> m_maximizeRestoreBox;
    // The box a maximized float was last placed in, so a refit acts only when its settings moved it.
    wlr_box m_floatingMaximizedBox{};
    FloatingGeometry m_floating;
    // Unapplied floating defaults stay in their configured units until the first float transition.
    std::optional<int> m_pendingFloatingWidthPx;
    std::optional<int> m_pendingFloatingHeightPx;
    std::optional<double> m_pendingFloatingWidth;
    std::optional<double> m_pendingFloatingHeight;
    std::optional<WindowPosition> m_pendingFloatingPosition;
    // The scrolling extent to restore when returned to tiled. A pixel rule stays pixel-based until first use.
    std::optional<int> m_savedScrollingExtentPx;
    std::optional<double> m_savedScrollingExtent;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_rootSurfaceDestroy{};
    wl_listener m_commit{};
    wl_listener m_configure{};
    wl_listener m_destroy{};
    wl_listener m_requestMove{};
    wl_listener m_requestResize{};
    wl_listener m_requestMaximize{};
    wl_listener m_requestMinimize{};
    wl_listener m_requestFullscreen{};
    wl_listener m_setParent{};
    wl_listener m_setTitle{};
    wl_listener m_setAppId{};
    wl_listener m_foreignActivate{};
    wl_listener m_foreignClose{};
    wl_listener m_foreignMinimize{};
    wl_listener m_foreignSetRectangle{};
    wl_listener m_foreignDestroy{};
    wl_listener m_extForeignDestroy{};
    wl_listener m_xRequestConfigure{};
    wl_listener m_xRequestActivate{};
    wl_listener m_xSetHints{};
    wl_listener m_xRequestDemandsAttention{};
    wl_listener m_xShapeChanged{};
    wl_listener m_xFrameExtentsChanged{};
    wl_listener m_xSetOpacity{};
    wl_listener m_xSetIcon{};
    wl_listener m_setDecorations{};
    static void onSetDecorations(wl_listener* listener, void* data);
    void handleSetDecorations();
    wl_listener m_dialogSetModal{};
    wl_listener m_dialogDestroy{};
  };

} // namespace umbriel
