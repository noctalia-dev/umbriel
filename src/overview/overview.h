#pragma once

#include "config/config.h"
#include "core/animation.h"
#include "overview/drag_navigation.h"
#include "overview/navigation.h"
#include "overview/preview_geometry.h"
#include "overview/search.h"
#include "overview/spread_geometry.h"
#include "overview/surface_mirror.h"
#include "scene/chrome_attachment.h"
#include "scene/hint_rect.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"
#include "scene/title_bar_icon.h"
#include "workspace/drop_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_border;
struct wlr_scene_blur;
struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_shadow;
struct wlr_scene_tree;
struct wlr_surface;
struct wlr_pointer;

namespace umbriel {

  enum class KeybindAction;
  class AppIcons;
  struct ChromeFrame;
  class LayerSurface;
  class Output;
  class Server;
  class View;
  class Workspace;
  class WorkspaceGroup;

  // Zoomed-out view of every workspace on every output, arranged as one vertical filmstrip per output. Clients are
  // never reconfigured: the real window trees are hidden and re-rendered as "cards", per-surface scene buffers sharing
  // the client textures and scaled by the scene graph. The overview is also an editor (click to focus, middle-click to
  // close, drag to relocate), so it owns pointer and keyboard input while open.
  class Overview : public Animatable {
  public:
    explicit Overview(Server& server);
    ~Overview() override;

    Overview(const Overview&) = delete;
    Overview& operator=(const Overview&) = delete;

    // Open, opening, or zooming back in.
    bool active() const { return m_active; }
    // Open and not already zooming back in: pointer/keyboard edits still apply. The IPC `overview` event reports this
    // as `open`, so clients drop overview-scoped surfaces while the windows are still hidden.
    bool interactive() const { return m_active && !m_closing; }
    bool spread() const { return m_spread; }
    // The modal switcher blocks panels even between clicks. Only a pending press blocks a local selector.
    bool hasPointerGrab() const { return switching() || hasPointerPress(); }
    bool hasPointerPress() const;
    bool switching() const { return m_switcher != nullptr; }
    uint32_t switcherHeldModifiers() const { return switching() ? m_switcher->held : 0; }
    void cycleSwitcher(bool reverse, bool hold, uint32_t modifiers, std::string_view scope = {}, bool openOnly = false);
    void cancelSwitcher();
    void switcherModifiers(uint32_t modifiers);
    void refreshAppIcons(const View* changed = nullptr);
    // True while a card mirrors `view`, so its client must keep drawing although its real frame is hidden.
    bool presentsLive(const View* view) const;

    // Open the workspace overview, or with `spread` the window spread. Opening one mode while the other is up switches
    // to it at once.
    void open(bool spread = false);
    // Close whichever mode is open, otherwise open the requested one. Switching modes is `open`'s job: a toggle never
    // restarts the opening animation of an overview that is already up.
    void toggle(bool spread = false);
    // Zoom back into each output's active workspace, restoring normal focus. The spread activates its highlighted
    // window instead.
    void close();
    // Activate `workspace` (no slide, the real trees are hidden), focus `focus`
    // so its column reveal shares the closing zoom, then restore keyboard focus
    // once the zoom lands. Null lets normal refocus choose the target.
    void closeToWorkspace(Workspace* workspace, View* focus, bool warpCursor = false, double releaseVelocity = 0);
    // Instant teardown with no animation (session lock, config reload, output loss).
    void forceClose();

    // Touchpad overview swipe. Presenting from closed opens the window spread when `spread`; an open overview keeps its
    // mode. `progress` is rubber-banded by the caller, so it can sit slightly outside [0, 1] at either end.
    // `releaseVelocity` is the speed the fingers were still moving at when they left, in overview progress per second,
    // and is zero for callers that are not a gesture.
    void gestureUpdate(double progress, bool spread);
    void gestureEnd(bool commitOpen, double releaseVelocity = 0);

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    // Advances the zoom and workspace-row animations; returns true while either is still running.
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    // The overview zooms every output at once.
    bool animatesOn(const Output* output) const override { return !switching() || output == m_switcher->output; }

    void onViewMapped(View* view);
    void onViewUnmapped(View* view, bool animateClose = true);
    void onViewPinnedChanged(View* view);
    void onViewFloatingChanged(View* view);
    void onViewWorkspaceChanged(View* view);
    // A dialog attached to or left `parent`: its card mirrors the dialogs over the window.
    void onViewAttachmentsChanged(View* parent);
    void onWorkspaceActivated(WorkspaceGroup* group);
    void onWorkspaceArranged(Workspace* workspace);
    void onWorkspaceInventoryChanged(WorkspaceGroup* group);
    void onFocusChanged();
    // Rebind cached selections after renderer replacement without advancing policy.
    void refreshEffectBindings();
    // Coalesce card geometry refreshes from view resize animation ticks. Views
    // advance before overlays, so the overview consumes the latest presented
    // size once per frame regardless of how many views resized together.
    void onViewPresentationChanged(View* view);
    void onOutputRemoved(Output* output);
    // A background- or bottom-layer surface on `output` mapped, unmapped, or changed layer: the mirrored stack has
    // to catch up while the real bottom layer is hidden.
    void onDesktopLayerChanged(Output* output);

    // Input entry points; called from Cursor/Keyboard while active.
    bool handleButton(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec);
    void handleMotion(double lx, double ly, uint32_t timeMsec, bool positionChanged);
    bool handleAxisNotch(bool vertical, double direction, double lx, double ly);
    // Swipe and finger-scroll input both arrive as content-direction deltas and share one navigation lifetime; the
    // source only selects the travel distances and decides who may end the gesture. Scroll samples are combined at
    // the pointer frame.
    void beginNavigation(wlr_pointer* pointer, NavigationSource source, double lx, double ly);
    void updateNavigation(double dx, double dy, uint32_t timeMsec);
    void endNavigation(bool cancelled, uint32_t timeMsec, NavigationSource source);
    // Drop an unfinished gesture whatever its source, leaving the filmstrip to settle on the active workspace.
    void cancelNavigation();
    bool consumeDragTail(wlr_pointer* pointer, bool vertical, bool stop);
    DragScrollOwner dragAxisOwner(bool vertical) const { return m_dragOwners[vertical ? 1 : 0]; }
    void handleTouchpadAxis(wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly);
    void handleTouchpadFrame();
    bool handleFallbackKey(uint32_t keysym, uint32_t modifiers);
    // Clear pending badge input for directional focus while interactive. Configured
    // actions retain their regular handlers throughout the closing animation.
    bool handleKeybindAction(KeybindAction action);
    // Step the active workspace `delta` rows down the filmstrip on `output` (null: wherever the pointer is). Returns
    // false at either end. The wheel and pointer drag use discrete steps;
    // touchpad navigation moves the rows continuously and selects on release.
    bool selectRelativeWorkspace(int delta, Output* output);
    // The workspace row a pointer drag at this point pans. The row extends along its scrolling axis across the
    // whole output, because its cards may overhang the centered workspace preview.
    Workspace* pointerScrollWorkspace(double lx, double ly);
    // The scale previews rest at once open. Gesture travel maps onto the settled layout, so it must not depend on
    // how far the zoom has come.
    static double settledZoom();
    bool dragging() const { return m_dragCard != nullptr || pointerScrollPressed() || m_spreadDragCard != nullptr; }
    bool cardDragging() const { return m_dragCard != nullptr; }
    const char* desiredCursor() const {
      if (m_dragCard != nullptr || m_spreadDragCard != nullptr || m_middleDragging) {
        return "grabbing";
      }
      if (m_closeHoverView != nullptr || (switching() && m_switcher->hover != nullptr)) {
        return "pointer";
      }
      return nullptr;
    }
    // Pointer scroll owns motion ahead of a card drag and suspends that card's edge scrolling.
    bool pointerScrollPressed() const { return m_pointerScrollButton != 0; }
    Workspace* dragScrollWorkspace(Output& output) const;
    void panDragStrip(Workspace& workspace, double position, bool interactiveScroll);
    // Convert layout pixels to preview rows at the current zoom.
    bool filmstripEdgeScrolling(Output& output, double speedPxPerSec);
    void advanceFilmstripEdgeScroll(Output& output, double speedPxPerSec, uint32_t elapsedMsec);

  private:
    static void onNavigationDeviceDestroyed(wl_listener* listener, void* data);
    struct DragStream {
      Overview* overview = nullptr;
      wlr_pointer* pointer = nullptr;
      wl_listener m_destroy{};
      static void onDestroy(wl_listener* listener, void* data);
      void handleDestroy();
      bool horizontal = false;
      bool vertical = false;
      bool draining = false;
      ~DragStream() { wl_list_remove(&m_destroy.link); }
    };
    std::list<DragStream> m_dragStreams;
    std::array<DragScrollOwner, 2> m_dragOwners{};
    bool m_finishingDrag = false;
    void trackDragAxis(wlr_pointer* pointer, bool vertical);
    void claimDragAxis(bool vertical, DragScrollOwner owner);
    void finishDragNavigation(bool drop);
    Output* dragOutput() const;
    void panDragNotch(bool vertical, int sign);
    void panDragRows(Output& output, double rows);
    void retargetDragScroll();
    void resolveDragTarget(double lx, double ly);
    void refreshDragTarget();
    Workspace* navigationWorkspace() const;
    // Pointer-identity membership test that never dereferences `workspace`: dynamic-workspace reconciliation can
    // prune a row while the drop state still holds it (navigationWorkspace()'s pattern).
    bool workspaceRowAlive(const Workspace* workspace) const;
    OverviewNavigation m_navigation;
    Output* m_navigationOutput = nullptr;
    Workspace* m_navigationWorkspace = nullptr;
    wlr_pointer* m_navigationPointer = nullptr;
    wl_listener m_navigationDeviceDestroy{};
    NavigationSource m_navigationSource = NavigationSource::Scroll;
    bool m_navigationHorizontalWorkspaces = false;
    bool m_navigationStarted = false;
    double m_navigationStart = 0;
    double m_navigationScale = 1;
    bool m_navigationCentered = false;
    // Finger-scroll deltas accumulated since the last pointer frame, and whether that axis reported a stop.
    double m_scrollDx = 0;
    double m_scrollDy = 0;
    bool m_scrollStopX = false;
    bool m_scrollStopY = false;
    uint32_t m_scrollTime = 0;
    struct Card;
    struct OutputState;

    struct CardSurface {
      Card* card = nullptr;
      // The window whose surface tree holds `surface`: the card's own, or a dialog attached to it.
      View* view = nullptr;
      wlr_surface* surface = nullptr;
      wlr_scene_buffer* sourceBuffer = nullptr;
      // The card's copy of `surface`, owned by `mirror`.
      wlr_scene_buffer* buffer = nullptr;
      std::unique_ptr<SurfaceMirror> mirror;
      // The workspace-strip miniature's copy of `surface`, owned by `mirror`; null without a strip.
      wlr_scene_buffer* miniBuffer = nullptr;
      int sx = 0;
      int sy = 0;
      bool isRoot = false;
      // Whether the latest walk of the card's surfaces reached `surface`. A surface that left the tree keeps its entry
      // until destroyed, and `sourceBuffer` may already be freed with its subsurface role.
      bool inTree = true;
    };

    // Fully open endpoints, before desktop zoom or pointer translation.
    struct SpreadReflow {
      wlr_fbox from{};
      wlr_fbox current{};
    };

    struct SpreadCard {
      // Fixed output clip above the card's fractional transform.
      wlr_scene_tree* clipTree = nullptr;
      std::optional<wlr_box> clip;
      SpreadBox cell{};
      SpreadReflow reflow;
      double scaleFrom = 1.0;
      double fittedScale = 1.0;
      bool included = true;
      double scale = 1.0;
    };

    // Where a card sits this frame, and how it draws: computed per mode, applied by layoutCard.
    struct CardPose {
      wlr_box box{};
      double zoom = 1.0;
      float opacity = 1.0F;
      float shadowAlpha = 1.0F;
      // Fractional box the card tree presents `box` at.
      wlr_fbox presented{};
    };

    // Close button and title pill drawn over a card in both overview modes, under `tree`.
    struct CardControls {
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* closeBackground = nullptr;
      wlr_scene_buffer* closeIcon = nullptr;
      wlr_scene_buffer* appIcon = nullptr;
      int appIconPixels = 0;
      std::array<float, 4> closeGlyphColor{};
      int closeIconPixels = 0;
      TitleBarGlyph closeGlyph{};
      wlr_box closeBox{};      // layout coordinates, for hit testing
      bool closeShown = false; // the button takes presses, even while a hover-only glyph is hidden
      wlr_scene_rect* captionBackground = nullptr;
      wlr_scene_buffer* caption = nullptr;
      // What the caption was rendered from. Only a caption cut to its width depends on that width: one whose uncut
      // width fits both the old and the new width renders the same.
      std::string captionMarkup;
      std::string captionFont;
      int captionMaxWidth = 0;
      int captionUncutWidth = 0;
      double captionScale = 0;
    };

    struct Card {
      Overview* overview = nullptr;
      OutputState* owner = nullptr;
      View* view = nullptr;
      size_t workspaceIndex = 0; // workspace index inside the output's group
      wlr_scene_tree* tree = nullptr;
      wlr_scene_tree* root() const { return spread.clipTree != nullptr ? spread.clipTree : tree; }
      // Parent of every `surfaces` buffer, at the card origin: the card's window and overlay slots live here, as they
      // live on the view's surface tree.
      wlr_scene_tree* surfaceTree = nullptr;
      wlr_scene_rect* shade = nullptr;
      wlr_scene_border* border = nullptr;
      int borderPadding = 0; // effect padding the ring was last laid out with, scaled
      SurfaceBlur blur;
      // Scaled copy of the view's drop shadow. Its tree lives under `tree` or, for a view whose shadow the workspace
      // pools below every tile, under the output's `tileShadows`.
      wlr_scene_tree* shadowTree = nullptr;
      wlr_scene_shadow* shadow = nullptr;
      // Scaled copy of the chrome the view carries beside its borders, such as a tab bar, under `tree`.
      std::unique_ptr<ViewChromeAttachment> chrome;
      std::unique_ptr<ViewChromeAttachment> frame;
      std::vector<std::unique_ptr<CardSurface>> surfaces;
      wlr_box box{}; // content box in layout coordinates
      wlr_fbox presentedBox{};
      wlr_scene_tree* badge = nullptr;
      wlr_scene_rect* badgeRect = nullptr;
      wlr_scene_buffer* badgeText = nullptr;
      int badgeWidth = 0;
      int badgeHeight = 0;
      std::array<float, 4> badgeBackground{};
      std::string shortcut;
      size_t shortcutMatched = 0;
      SpreadCard spread;
      CardControls controls;
      // The card's miniature copies, under the owner's `stripMinis` and clipped to its workspace's strip tile.
      wlr_scene_tree* miniTree = nullptr;
      wlr_scene_tree* miniContent = nullptr;
      wlr_scene_rect* miniShade = nullptr;
    };

    // Only the currently displayed slots own mirrors. Their addresses stay stable for surface callbacks.
    struct SwitchTile {
      ~SwitchTile();
      Card card;
      SurfaceShadow shadow;
      wlr_scene_rect* frame = nullptr;
      wlr_scene_rect* fill = nullptr;
      wlr_scene_buffer* icon = nullptr;
      wlr_scene_buffer* title = nullptr;
      wlr_scene_buffer* subtitle = nullptr;
      wlr_scene_buffer* close = nullptr;
      wlr_scene_rect* minimized = nullptr;
      std::string titleText, subtitleText;
      int captionWidth = 0;
      wlr_scene_buffer* fallback = nullptr;
      wlr_box target{}, closeBox{};
      wlr_fbox from{}, to{}, current{};
      int depth = 0;
    };
    struct Switcher {
      ~Switcher();
      Output* output = nullptr;
      View* original = nullptr;
      View* hover = nullptr;
      View* pressed = nullptr;
      bool closePressed = false;
      bool allOutputs = true;
      bool workspaceOnly = false;
      uint32_t held = 0;
      bool pendingLayout = false;
      double scroll = 0;
      std::vector<View*> windows;
      size_t selected = 0;
      size_t firstRow = 0;
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* scrim = nullptr;
      wlr_scene_rect* panel = nullptr;
      wlr_scene_buffer* count = nullptr;
      wlr_box panelBox{};
      std::vector<std::unique_ptr<SwitchTile>> tiles;
      AnimatedValue motion;
      double motionPixels = 0;
    };

    void finishSwitcher(View* target);
    void refreshSwitcher(View* removed = nullptr);
    void selectSwitcher(int direction, bool byRow = false);
    void layoutSwitcher();
    void presentSwitcher();
    void layoutSwitchPreview(SwitchTile& tile);
    void presentSwitchChild(const SwitchTile& tile, wlr_scene_node* node, const wlr_box& box);
    void presentSwitchLabel(const SwitchTile& tile, wlr_scene_buffer* label);
    void updateSwitchTile(SwitchTile& tile);
    SwitchTile* switchTileAt(double lx, double ly) const;
    void hoverSwitcher(SwitchTile* tile);
    void switcherButton(uint32_t button, bool pressed, double lx, double ly);
    bool switcherKey(uint32_t keysym);
    std::unique_ptr<Switcher> m_switcher;
    AppIcons& appIcons();
    void updateSpreadIcon(Card& card);
    std::unique_ptr<AppIcons> m_appIcons;
    struct ShortcutAssignment {
      View* view = nullptr;
      std::string label;
    };

    // One surface of the output's mirrored stack: a background- or bottom-layer surface copied into every workspace
    // preview. `tree` is the layer surface's own scene tree, re-resolved every layout, and the source of both the
    // mirror geometry and its color state.
    struct DesktopSurface {
      Overview* overview = nullptr;
      OutputState* state = nullptr;
      wlr_surface* surface = nullptr;
      wlr_scene_tree* tree = nullptr;
      std::unique_ptr<SurfaceMirror> mirror;
    };

    // One mirrored surface inside one row, a copy owned by `source->mirror`. The real bottom layer is hidden while the
    // overview is open, so these copies are the only place its surfaces are sampled.
    struct DesktopMirror {
      DesktopSurface* source = nullptr;
      wlr_scene_buffer* buffer = nullptr;
    };

    // Resolved stack entry, ordered bottom to top.
    struct DesktopEntry {
      wlr_surface* surface = nullptr;
      wlr_scene_tree* tree = nullptr;
    };

    // One workspace row's backdrop: the flat fill, plus one mirror per stack surface drawn over it when
    // `[overview] workspace_wallpaper` is on. The fill is what an output with an empty stack shows.
    struct WorkspaceBackground {
      wlr_scene_tree* tree = nullptr;
      wlr_scene_tree* content = nullptr;
      wlr_scene_shadow* shadow = nullptr;
      wlr_scene_rect* fill = nullptr;
      std::vector<std::unique_ptr<DesktopMirror>> mirrors;
    };

    // One workspace in the spread's strip: a miniature (wallpaper copies plus every window's live copy) and its name.
    struct StripTile {
      Workspace* workspace = nullptr;    // refreshed every layout from the output's group
      WorkspaceBackground background;    // fill and wallpaper copies, clipped to the thumb, under `stripMinis`
      wlr_scene_rect* frame = nullptr;   // active ring, under the thumb
      wlr_scene_rect* hint = nullptr;    // drop-target fill over the miniature, under the output's `strip`
      wlr_scene_buffer* label = nullptr; // name, under the output's `strip`
      wlr_fbox thumb{};
      wlr_fbox box{}; // thumb plus label line, layout coordinates, for hit testing
      // What the label was rendered from.
      std::string labelMarkup;
      int labelMaxWidth = 0;
      double labelScale = 0;
    };

    struct OutputState {
      Output* output = nullptr;
      wlr_scene_tree* tree = nullptr;
      wlr_scene_blur* backgroundBlur = nullptr;
      wlr_scene_rect* backgroundTint = nullptr;
      // Card shadows the real scene draws below every tile, above the workspace backgrounds and below every card.
      wlr_scene_tree* tileShadows = nullptr;
      std::vector<WorkspaceBackground> workspaceBackgrounds;
      std::vector<std::unique_ptr<Card>> cards;
      std::vector<std::unique_ptr<DesktopSurface>> desktop;
      // Filmstrip position in workspace rows: 1.5 sits halfway between rows 1 and 2. Wheel steps, keyboard moves and
      // touchpad releases all animate this one value; a gesture in flight snaps it to follow the fingers.
      AnimatedValue rowScroll;
      size_t activeWorkspaceIndex = 0;
      // Close snapshots fading in `tree`, moved out before the tree goes so the server can reap them.
      std::vector<CloseSnapshotId> closeSnapshots;
      SpreadReflow inset;
      // The spread's workspace strip with `[overview.spread] workspace_strip`, right above the tint and below every
      // workspace background: tile backgrounds, then `stripMinis` (one tree per card for its miniature copies), then
      // hints and labels. Null otherwise.
      wlr_scene_tree* strip = nullptr;
      wlr_scene_tree* stripMinis = nullptr;
      std::vector<StripTile> stripTiles;
    };

    // Workspace preview placement for one output at the current progress. Previews
    // step along the output's workspace axis; the other axis stays centered.
    struct PreviewMetrics {
      wlr_box outputBox{};
      // Output box minus the layer-shell exclusive zones. Panels of the top and
      // overlay layers draw over the overview, so on-output is not the same as
      // on-screen for anything the overview wants readable.
      wlr_box usableBox{};
      double zoom = 1.0;
      double outputScale = 1.0;
      int outputPixelWidth = 0;
      int outputPixelHeight = 0;
      WorkspaceAxis axis = WorkspaceAxis::Vertical;
      double previewW = 0;
      double previewH = 0;
      double gap = 0;
    };

    static void onCardSurfaceCommit(void* data);
    static void onCardSurfaceDestroy(void* data);
    // One walk over a card's surfaces, for one window of it, offset from the card window's root surface.
    struct CardWalk {
      Card* card = nullptr;
      View* view = nullptr;
      int dx = 0;
      int dy = 0;
    };
    // The card window's surfaces, then those of every dialog attached to it at their offset over the window.
    static void forEachCardSurface(Card* card, void (*visit)(wlr_surface*, int, int, void*));
    static void addCardSurface(wlr_surface* surface, int sx, int sy, void* data);
    static void syncCardSurface(wlr_surface* surface, int sx, int sy, void* data);
    static void syncCardSurfaces(Card* card);
    static void onDesktopSurfaceCommit(void* data);
    static void onDesktopSurfaceDestroy(void* data);

    // Preview scale for the current open or close progress.
    double zoom() const;
    // How much of the desktop's own chrome (window shadows, pinned windows) shows: 1 at rest on the desktop, fading to
    // 0 over the first stretch of the open, so a close brings it back while the zoom is still settling.
    float desktopChromeAlpha() const;
    // Upper bound on how far any visible card pixel moves per unit of zoom animation value, for ending a spring once
    // its remaining motion can no longer change a pixel.
    double zoomPixelsPerUnit() const;
    static bool previewMetrics(const OutputState& state, const Server& server, double zoom, PreviewMetrics& out);
    static PreviewProjection previewProjection(const PreviewMetrics& metrics);
    static wlr_box roundedPreviewBox(const wlr_fbox& box);
    static void presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented);
    // The workspace preview's box in layout coordinates.
    static wlr_box previewBox(const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex);
    static wlr_fbox
    previewPresentationBox(const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex);
    static wlr_fbox projectPreviewBox(
        const PreviewMetrics& metrics, const wlr_fbox& world, double workspaceScroll, size_t workspaceIndex
    );
    void finishRowScrollSpringTail(OutputState& state, const PreviewMetrics& metrics) const;

    bool beginPresentation();
    void buildState();
    void populateCards(OutputState& state);
    Card* createCard(OutputState& state, View* view, size_t workspaceIndex);
    // Orders an output's cards, in the scene and in `state.cards`, as its workspaces stack their windows.
    void restackCards(OutputState& state);
    void snapshotCardForClose(Card& card);
    // Destroys an output state's tree, first moving its fading close snapshots to the overview root.
    void destroyStateTree(OutputState& state);
    void destroyCard(Card* card);
    void layoutCardShadow(Card& card, double zoom, float alpha) const;
    static void destroyCardShadow(Card& card);
    // Lay the card's chrome copy over `world`, the view's presented box, at `zoom`, or drop it with the view's chrome.
    void layoutCardChrome(Card& card, const wlr_box& world, int borderInset, double zoom, float alpha) const;
    static void syncCardBuffer(CardSurface& entry);
    // The size `surface` is shown at in its view, through the view's scene buffer `source`.
    static void viewSurfaceSize(wlr_scene_buffer* source, const wlr_surface* surface, int* width, int* height);
    void dropCard(View* view);
    void rebuildCard(View* view);
    OutputState* stateFor(const Output* output);
    OutputState* stateForWorkspace(const Workspace* workspace);
    Card* findCard(const View* view);
    WorkspaceBackground createWorkspaceBackground(OutputState& state) const;
    // Mapped background- and bottom-layer surfaces of `output`, in render order.
    void collectDesktopSurfaces(const Output& output, std::vector<DesktopEntry>& out) const;
    // Re-resolves the output's mirrored stack, rebuilding every row's mirrors when its surfaces changed.
    void refreshDesktop(OutputState& state);
    void clearDesktop(OutputState& state) const;
    void createRowMirrors(OutputState& state, WorkspaceBackground& background) const;
    // Points every mirror at its surface's committed buffer and copies its color state.
    void syncDesktopMirrors(const OutputState& state) const;
    static bool desktopSourceBox(const DesktopSurface& source, wlr_box& out);
    // The live scene buffer the desktop surface draws through, or null.
    static wlr_scene_buffer* desktopSourceBuffer(const DesktopSurface& source);

    void applyProgress();
    // Applies `alpha` to every pinned window and full opacity to every other.
    void applyPinnedOpacity(float alpha) const;
    void layoutOutput(OutputState& state);
    void layoutCard(Card& card, const PreviewMetrics& metrics, double workspaceScroll, const View* liveTarget);
    bool layoutCardSurfaces(
        Card& card, const PreviewMetrics& metrics, const wlr_box& geometry, const ChromeFrame& cardFrame,
        int surfaceRadius, int cardSurfaceRadius, int titleBarHeight, float cardOpacity
    );
    // The output a card is drawn on: the invoking output for a gathered spread, otherwise its owner.
    Output* cardOutput(const Card& card) const;
    wlr_scene_tree* cardParent(OutputState& state) const;
    CardPose workspaceCardPose(
        const Card& card, const PreviewMetrics& metrics, double workspaceScroll, const wlr_box& world
    ) const;
    CardPose spreadCardPose(Card& card, const PreviewMetrics& metrics, const wlr_box& world);
    wlr_fbox projectSpreadBox(
        SpreadReflow& reflow, const wlr_fbox& desktop, const wlr_fbox& target, double scale, double progress
    );
    // Corner radius of a workspace background, the same in both modes.
    int workspaceBackgroundRadius() const;
    void layoutWorkspaceBackgrounds(OutputState& state, const PreviewMetrics& metrics) const;
    // The spread wallpaper's fully open endpoint.
    SpreadBox spreadInsetBox(const OutputState& state, const PreviewMetrics& metrics) const;
    void layoutSpreadBackground(OutputState& state, const PreviewMetrics& metrics);
    // `roundToFull` rounds output-spanning mirrors against `full` instead of their own box.
    void layoutBackgroundRow(
        const WorkspaceBackground& background, const PreviewMetrics& metrics, const wlr_box& full, int radius,
        bool roundToFull, const wlr_fbox& presented, double tileScale = 1.0
    ) const;
    SpreadBox spreadCardOrigin(const Card& card) const;
    void refreshSpreadLayout();
    // Every workspace background of an output: the filmstrip rows, then the strip tiles' miniatures.
    template <typename State, typename Visit> static void forEachBackground(State& state, Visit&& visit) {
      for (auto& background : state.workspaceBackgrounds) {
        visit(background);
      }
      for (auto& tile : state.stripTiles) {
        visit(tile.background);
      }
    }
    // The strip's tiles and the usable box left for the spread grid; the whole usable box without a strip.
    SpreadStrip spreadStripLayout(const OutputState& state, const PreviewMetrics& metrics) const;
    void layoutSpreadStrip(OutputState& state, const PreviewMetrics& metrics);
    // Places a card's miniature inside its workspace's tile, derived from where layoutCard put its surfaces.
    void layoutCardMini(Card& card, const View* liveTarget) const;
    Workspace* stripTileAt(double lx, double ly) const;
    // Ends a spread card drag, moving its window to `target` when that is another workspace.
    void endSpreadDrag(Workspace* target);
    // Lays out the card's close button and title pill; `radius` is the card's zoomed corner radius and
    // `titleBarHeight` the zoomed title bar above the content box, which the close button moves up over.
    void layoutCardControls(Card& card, const PreviewMetrics& metrics, int radius, int titleBarHeight);
    bool handleSpreadButton(uint32_t button, bool pressed, double lx, double ly);
    bool handleSpreadKey(uint32_t keysym);
    void selectSpreadCard(Card* card);
    // Closes as close() does, carrying a released swipe's speed.
    void dismiss(double releaseVelocity);
    // Refreshes a card's animation and persistent effect slots from its view.
    void syncCardEffects(Card& card);
    void syncCardEffects();
    // The window a focus or close action would act on right now: the focused view of the active workspace on the
    // output holding the cursor. Null when that workspace is empty, which is also when those actions do nothing.
    View* liveTargetView() const;
    // The overview holds the keyboard, but the live target keeps its focus chrome and active state.
    void activateLiveTarget();
    bool cardIsFocused(const Card& card, const View* liveTarget) const;
    std::array<float, 4> cardBorderColor(const Card& card, const View* liveTarget) const;
    void assignShortcuts();
    void renderCardShortcut(Card& card);
    bool handleShortcutKey(uint32_t keysym);
    void refreshShortcutMatches();
    void clearShortcutInput();
    void updateShortcutAssignments();

    // `releaseVelocity` is the speed a gesture left behind, in overview progress per second, and is zero for every
    // other caller: it starts the zoom spring from the speed the fingers had instead of from rest.
    void startAnimation(double target, bool closing, double releaseVelocity = 0);
    // Move one output's filmstrip onto row `target`. `releaseVelocity` is the speed a touchpad gesture left behind,
    // in rows per second, and is zero for every other caller.
    void animateRow(OutputState& state, double target, double releaseVelocity = 0);
    void finishAnimation();
    void beginClose(View* focus, double releaseVelocity = 0, bool warpCursor = false);
    void teardown();
    // Hand the seat back after teardown: `focus`, or normal refocus when null or unmapped.
    void restoreFocus(View* focus);
    void scheduleFrames() const;

    Card* cardAt(double lx, double ly);
    // The card whose visible close button is under a point.
    Card* closeButtonAt(double lx, double ly);
    // Tracks the close button under the pointer: its hover tint and the pointer cursor.
    void updateCloseHover(double lx, double ly);
    // The tab under a point on a preview's tab bar.
    View* tabAt(double lx, double ly);
    // Hit-test a workspace preview. `extendScrollingAxis` widens the boxes over the whole output along the
    // scrolling axis (overhanging cards must stay targetable there). `extendFilmstripEnds` is drop-targeting
    // only: the rows at either end of the filmstrip claim the space out to the output edge along the workspace
    // axis, so a card released past the last preview lands on the end workspace instead of nowhere. Wheel,
    // pointer-scroll and navigation lookups pass it false and keep the narrow preview hitbox in those extremes.
    Workspace* workspaceAtPoint(
        double lx, double ly, OutputState** outState, size_t* outIndex, bool extendScrollingAxis,
        bool extendFilmstripEnds
    ) const;
    WorkspaceGroup* workspaceGapAt(double lx, double ly, OutputState** outState, size_t* outIndex, wlr_box* outHintBox);
    Workspace* preferredWorkspace() const;
    void clearMiddlePress();

    void beginDrag();
    void updateDrag(double lx, double ly);
    void endDrag(bool drop, bool animate = true);
    // Edge scroll can leave a filmstrip between rows under a held card. Once the drag ends, every output's rows not
    // already headed to its active workspace animate there.
    void settleRowsOnActiveWorkspace();
    void syncWorkspaceRows(OutputState& state, WorkspaceGroup& group);
    void showDropHint(
        const wlr_box& worldBox, const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex,
        Output* output
    );
    void showWorkspaceInsertHint(Output* output, const wlr_box& box);
    void hideDropHint();

    Server* m_server = nullptr;
    OverviewSearch m_search;
    wlr_scene_tree* m_tree = nullptr; // SceneRoot::Overview
    std::unique_ptr<HintRect> m_dropHint;
    std::vector<std::unique_ptr<OutputState>> m_outputs;

    bool m_spread = false;
    bool m_spreadLayoutDirty = true;
    bool m_spreadClosePressed = false;
    bool m_spreadBackgroundPressed = false;
    Output* m_spreadOutput = nullptr;
    View* m_spreadSelected = nullptr;
    wlr_scene_tree* m_spreadTree = nullptr;
    std::vector<Card*> m_spreadOrder;
    size_t m_spreadColumns = 0;
    AnimatedValue m_spreadReflow;
    // Maximum physical edge travel measured alongside the aligned endpoints during layout.
    double m_spreadZoomPixels = 0;
    double m_spreadReflowPixels = 0;
    static constexpr double kSpreadHiddenFade = 0.25;
    // Card following the pointer in the spread toward a strip tile; m_pressX/Y hold where the press began.
    Card* m_spreadDragCard = nullptr;
    double m_spreadDragX = 0;
    double m_spreadDragY = 0;
    // Strip tile under the pointer (hover ring, drop target) and the one a left press began on. Compared by identity
    // only: a pruned row may leave them dangling until the next motion.
    Workspace* m_stripHover = nullptr;
    Workspace* m_stripPressWorkspace = nullptr;

    bool m_active = false;
    bool m_closing = false;
    double m_progress = 0;
    double m_targetProgress = 0;
    double m_progressFrom = 0;
    AnimatedValue m_zoomAnim;
    View* m_pendingFocus = nullptr;
    bool m_pendingCursorWarp = false;
    bool m_cardPresentationDirty = false;
    bool m_gestureOpenedHere = false;
    // Set by an abandoned opening swipe: teardown shows the pads the opening hid again.
    bool m_restorePads = false;
    bool m_shortcutsDirty = true;
    std::string m_shortcutInput;
    std::vector<ShortcutAssignment> m_shortcutAssignments;
    size_t m_shortcutLabelCapacity = 0;
    // Output under the pointer, which is the output the live target resolves against.
    Output* m_pointerOutput = nullptr;

    Card* m_pressCard = nullptr;
    // The window whose close button the left button went down on; it closes if released over the same button.
    View* m_closePressView = nullptr;
    // The window whose close button the pointer is over; it shows the hover tint and the pointer cursor.
    View* m_closeHoverView = nullptr;
    Workspace* m_pressWorkspace = nullptr;
    View* m_pressTab = nullptr;
    double m_pressX = 0;
    double m_pressY = 0;
    Card* m_middlePressCard = nullptr;
    Output* m_middleOutput = nullptr;
    double m_middlePressX = 0;
    double m_middlePressY = 0;
    // Travel along the pressed output's workspace axis since the last step.
    double m_middleAccum = 0;
    uint32_t m_pointerScrollButton = 0;
    bool m_middleDragging = false;
    // Set once a drag locks across the workspace axis, whether or not a strip was there to pan.
    bool m_middlePanning = false;
    bool m_middleScrolling = false;

    Card* m_dragCard = nullptr;
    // Last pointer position the drag followed; refreshDragTarget() re-resolves the drop from it.
    double m_dragPointerX = 0;
    double m_dragPointerY = 0;
    double m_dragOffsetX = 0;
    double m_dragOffsetY = 0;
    Workspace* m_dragSourceWorkspace = nullptr;
    int m_dragSourceColumn = -1;
    int m_dragSourceRow = -1;
    std::optional<DropColumnWidth> m_dragSourceWidth;
    ColumnHeights m_dragSourceHeights;
    // A dragged card that is a tab carries its whole group.
    LiftedTabGroup m_dragTabGroup;
    DropTarget m_drop{};
    WorkspaceGroup* m_dropWorkspaceGroup = nullptr;
    size_t m_dropWorkspaceIndex = 0;
  };

} // namespace umbriel
