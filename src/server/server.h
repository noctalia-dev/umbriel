#pragma once
#include "config/change.h"
#include "config/value_parse.h"
#include "core/animation.h"
#include "core/application_scope.h"
#include "core/dirty.h"
#include "input/keyboard_layout.h"
#include "input/lid_state.h"
#include "input/pending_releases.h"
#include "input/shortcuts_inhibit.h"
#include "input/surface_layouts.h"
#include "output/connector_hdr_state.h"
#include "output/enable_overrides.h"
#include "scene/border_rect.h"
#include "scene/effect_registry.h"
#include "scene/effect_selection.h"
#include "scene/surface_shadow.h"
#include "server/focus.h"
#include "view/registry.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unordered_set>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

struct wlr_allocator;
struct wlr_backend;
struct wlr_box;
struct wlr_compositor;
struct wlr_content_type_manager_v1;
struct wlr_image_description_v1_data;
struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1;
struct wlr_ext_image_copy_capture_session_v1;
struct wlr_ext_image_capture_source_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_idle_inhibit_manager_v1;
struct wlr_idle_notifier_v1;
struct wlr_input_device;
struct wlr_keyboard;
struct wlr_keyboard_shortcuts_inhibit_manager_v1;
struct wlr_keyboard_shortcuts_inhibitor_v1;
struct wlr_layer_shell_v1;
struct wlr_output;
struct wlr_output_layout;
struct wlr_pointer_constraints_v1;
struct wlr_pointer_gestures_v1;
struct wlr_relative_pointer_manager_v1;
struct wlr_renderer;
struct wlr_scene;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct wlr_scene_output_layout;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_security_context_manager_v1;
struct wlr_security_context_v1_state;
struct wlr_session;
struct wlr_session_lock_manager_v1;
struct wlr_session_lock_v1;
struct wlr_surface;
struct wlr_tablet;
struct wlr_tablet_manager_v2;
struct wlr_tablet_pad;
struct wlr_tablet_v2_tablet;
struct wlr_tablet_v2_tablet_pad;
struct wlr_tearing_control_manager_v1;
struct wlr_xdg_activation_v1;
struct wlr_xdg_activation_token_v1;
struct wlr_xdg_decoration_manager_v1;
struct wlr_xdg_shell;
struct wlr_xdg_toplevel_tag_manager_v1;
struct wlr_server_decoration_manager;
struct wlr_ext_workspace_group_handle_v1;
struct wlr_ext_workspace_handle_v1;
struct wlr_ext_workspace_manager_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_output_manager_v1;
struct wlr_output_configuration_v1;
struct wlr_scene_tree;
struct wlr_virtual_keyboard_manager_v1;
struct wlr_virtual_pointer_manager_v1;
struct wlr_virtual_pointer_v1;

namespace umbriel {
  enum class ContentType;
  struct ConfigEffects;

  enum class ScreenCastCommandKind : uint8_t {
    Clear,
    SetOutput,
    SetWindow,
    FollowWindow,
    FollowOutput,
    FollowStop,
  };

  struct ScreenCastCommand {
    ScreenCastCommandKind kind = ScreenCastCommandKind::Clear;
    std::string value;
    uint64_t serial = 0;
  };

  // Slow tick that ferries wl_surface.frame callbacks to mapped toplevels that are off the rendered scene but could not
  // be told they are suspended (X11 windows and xdg clients older than version 6). wlroots' scene helper only walks
  // enabled scene nodes, so such a view otherwise never receives another frame_done and a client that gates its
  // game/network loop on the frame callback stalls. A suspended view gets none: clients such as Firefox detect
  // occlusion only from a long callback gap, and a slow tick reads as a slow display that drops video frames.
  inline constexpr int kBackgroundFrameIntervalMs = 100;
  // Longest a resizing reflow holds for its clients' redraw before it moves on without them.
  inline constexpr double kRedrawWaitMs = 150.0;
  // Longest a held close snapshot stays: a safety net well past kRedrawWaitMs, released by the switch before then.
  inline constexpr double kMaxCloseHoldMs = 1000.0;
  inline constexpr std::string_view kLaunchTokenEnvironment = "UMBRIEL_LAUNCH_TOKEN";

  // The pid of the process owning a surface's Wayland connection, or -1 when the surface has no client or the kernel
  // cannot represent that pid in the compositor's pid namespace.
  pid_t surfaceClientPid(const wlr_surface* surface);

  enum class WheelDirection;
  struct Keybind;
  struct GlobalShortcutBind;

  class Cursor;
  class EisInput;
  class InputCapture;
  class GlobalShortcuts;
  class BackendManager;
  class DrmLeaseManager;
  class FocusManager;
  class Xwayland;
  class ConfigWatcher;
  class InputMethodRelay;
  class Gestures;
  class ColorManager;
  struct ColorDescription;
  class DmabufImplicitBarrier;
  class BackgroundEffectManager;
  class SyncobjAcquireBarrier;
  class SyncobjSupersededRelease;
  class SyncobjUnmapRelease;
  class HintRect;
  class Keyboard;
  class KeyboardLeds;
  class LayerSurface;
  class Output;
  class Overview;
  class Seat;
  class SessionLock;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct DisplacedWorkspace;
  struct WorkspaceLaunchAnchor;
  class ScratchpadManager;
  class ConfigBanner;
  class Cheatsheet;
  class QuitConfirm;
  class Ipc;
  class CaptureScaleProtocol;

  class Server {
  public:
    static constexpr uint32_t kLayerCount = 4;

    Server();
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(const char* startupCmd = nullptr);
    void run();
    void stop();
    void requestSessionExit();
    bool stopping() const { return m_stopping; }

    wl_display* display() const { return m_display; }
    wlr_compositor* compositor() const { return m_compositor; }
    // Null when general.xwayland is off or the Xwayland server could not be created.
    Xwayland* xwayland() const { return m_xwayland.get(); }
    EisInput* eisInput() const { return m_eisInput.get(); }
    InputCapture* inputCapture() const { return m_inputCapture.get(); }
    GlobalShortcuts* globalShortcuts() const { return m_globalShortcuts.get(); }
    bool physicalInputDevice(const wlr_input_device* device) const;
    bool keyboardKeyConsumed(wlr_keyboard* keyboard, uint32_t keycode) const;
    wlr_backend* backend() const { return m_backend; }
    wlr_session* session() const { return m_session; }
    wlr_renderer* renderer() const { return m_renderer; }
    wlr_allocator* allocator() const { return m_allocator; }
    wlr_scene* scene() const { return m_scene; }
    ContentType surfaceContentType(wlr_surface* surface) const;
    // The security-context metadata for a restricted client, or null for a
    // client on the ordinary socket.
    const wlr_security_context_v1_state* clientSecurityContext(const wl_client* client) const;
    // True while a live cursor session is attached to a capture source of this output.
    bool hasCopyCaptureFor(const wlr_output* output) const;
    // True while a live image-copy session reads `output` as a whole.
    bool outputCaptured(const wlr_output* output) const;
    wlr_tearing_control_manager_v1* tearingControlManager() const { return m_tearingControlManager; }
    // True when any surface in the tree, subsurfaces included, carries the async tearing-control hint.
    bool surfaceTreeTearingAsync(wlr_surface* surface) const;
    ColorManager* colorManager() const { return m_colorManager.get(); }
    BackgroundEffectManager* backgroundEffect() const { return m_backgroundEffect.get(); }
    const ColorDescription* surfaceImageDescription(wlr_surface* surface) const;
    const ColorDescription* surfaceTreeHdrDescription(wlr_surface* surface) const;
    void updateColorPreferences();
    wlr_scene_tree* xdgTree() const { return m_xdgTree; }
    wlr_scene_tree* scratchpadTree() const { return m_scratchpadTree; }
    ScratchpadManager* scratchpadManager() const { return m_scratchpadManager.get(); }
    // Between layer-shell background and bottom: overview wallpaper blur renders
    // before bottom-layer surfaces so they remain sharp.
    wlr_scene_tree* overviewBlurTree() const { return m_overviewBlurTree; }
    // Between windows and the drag/insert-hint tree: overview cards render here
    // while the real window trees are disabled.
    wlr_scene_tree* overviewTree() const { return m_overviewTree; }
    Overview* overview() const { return m_overview.get(); }
    ConfigBanner* configBanner() const { return m_configBanner.get(); }
    Cheatsheet* cheatsheet() const { return m_cheatsheet.get(); }
    QuitConfirm* quitConfirm() const { return m_quitConfirm.get(); }
    // Above xdg windows, below layer-shell top/overlay (drag/drop insert hint).
    wlr_scene_tree* dragTree() const { return m_dragTree; }
    // Parent for wl_data_device drag icons; moved to the cursor while a drag is active.
    wlr_scene_tree* dragIconTree() const { return m_dragIconTree; }
    // Creates the border light layer once the scene exists, or destroys it and unregisters it from the scene.
    void setEffectLightLayer(bool present);
    // Above top panels, below overlay/lock (fullscreen xdg views).
    wlr_scene_tree* fullscreenTree() const { return m_fullscreenTree; }
    wlr_scene_tree* pinnedTree() const { return m_pinnedTree; }
    // Override-redirect X11 windows (menus, tooltips, drag icons), above every window.
    wlr_scene_tree* xwaylandUnmanagedTree() const { return m_xwaylandUnmanagedTree; }
    wlr_scene_tree* imPopupTree() const { return m_imPopupTree; }
    wlr_scene_tree* lockTree() const { return m_lockTree; }
    wlr_scene_tree* shellLayerTree(uint32_t layer) const;
    wlr_output_layout* outputLayout() const { return m_outputLayout; }
    wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }
    InputMethodRelay* inputMethodRelay() const { return m_inputMethodRelay.get(); }
    Seat* seat() const { return m_seat.get(); }
    Cursor* cursor() const { return m_cursor.get(); }
    EffectRegistry& effects() { return m_effects; }
    const EffectRegistry& effects() const { return m_effects; }
    EffectSlot& cursorEffectSlot() { return m_cursorEffectSlot; }
    const EffectSlot& cursorEffectSlot() const { return m_cursorEffectSlot; }
    EffectHoldCounts effectHoldCounts(const EffectPool& pool, const EffectSlot* excluded = nullptr) const;
    std::vector<std::string> runtimeEffectSelectors() const;
    std::vector<View*> sortedEffectViews() const;
    void resolveEffectSlot(EffectSlot& slot, EffectKind kind, bool active = true);
    void resolveOutputEffect(Output& output);
    void reconcileEffectSelections();
    EffectSlotActionResult
    applyEffectAction(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument);
    // Nested callbacks can change focus/rules while rendering. Such changes
    // defer effect selection to the owning view's idle callback.
    bool handlingOutputFrame() const { return m_outputFrameDepth != 0; }
    void beginOutputFrame() { ++m_outputFrameDepth; }
    void endOutputFrame() { --m_outputFrameDepth; }

    // Central animation tick: advances every registered owner once per msec and
    // reports whether anything is still animating.
    bool tickAnimations(double nowMsec);
    bool animationsActive() const;
    bool animationsActiveFor(const Output* output) const;
    // No animation is running, no workspace has an arrange waiting for the next frame, and every mapped window has
    // committed its latest configure.
    bool settled() const;
    // Whole milliseconds on the clock every animation ticks from, for timers and effect time. It follows the monotonic
    // clock unless a test build froze it.
    uint64_t animationClockMsec() const;
    // The animation clock, in fractional milliseconds, at a CLOCK_MONOTONIC instant such as an output's latest vblank.
    // Frames tick from it, so motion steps keep sub-millisecond spacing.
    double animationFrameClockMsec(double monotonicMsec) const;
#ifdef UMBRIEL_HARNESS
    void freezeAnimationClock();
    // Moves a frozen clock forward and schedules a frame on every output. False when the clock is not frozen.
    bool advanceAnimationClock(uint64_t ms);
    // Continues from the frozen time, so animation time never runs backwards.
    void resumeAnimationClock();
    bool animationClockFrozen() const { return m_frozenAnimationClockMsec.has_value(); }
    void emitRendererLostForTest();
    [[nodiscard]] bool injectPlaneCursor(std::string_view spec, std::string* error);
#endif
    Ipc* ipc() const { return m_ipc.get(); }
    const ScreenCastCommand& screenCastCommand() const { return m_screenCastCommand; }
    void setScreenCastActive(bool active);
    void clearScreenCastTarget();
    bool setScreenCastOutput(const Output& output, std::string* error = nullptr);
    bool setScreenCastWindow(const View& view, std::string* error = nullptr);
    bool followScreenCastWindow(std::string* error = nullptr);
    bool followScreenCastOutput(std::string* error = nullptr);
    void stopFollowingScreenCast();
    void confirmScreenCastDynamic();
    void confirmInputEmulation();
    void confirmInputCapture(bool remember = false);
    void confirmGlobalShortcuts();
    void failGlobalShortcuts();
    void dismissConfirmation();
    // Owners register themselves for the frame tick. The registry is kept in phase order, so the three traversals above
    // never re-state which owners exist or in what order they run.
    void registerAnimatable(Animatable* animatable);
    void unregisterAnimatable(Animatable* animatable);
    [[nodiscard]] HintRect& insertHint();
    void hideInsertHint();
    uint64_t uptimeMs() const;
    SessionLock* sessionLock() const { return m_sessionLock.get(); }
    ConnectorHdrState& connectorHdrState() { return m_connectorHdrState; }
    bool sessionLocked() const { return m_sessionLocked; }
    const std::string& activeSubmap() const {
      static const std::string empty;
      return m_activeSubmaps.empty() ? empty : m_activeSubmaps.back();
    }
    // Distinct from activeSubmap(): the stack can hold an entry whose name is
    // empty, and the submap-reset action keys off depth, not the name.
    bool inSubmap() const { return !m_activeSubmaps.empty(); }
    void pushSubmap(const std::string& name);
    void popSubmap();
    wlr_foreign_toplevel_manager_v1* foreignToplevelManager() const { return m_foreignToplevelManager; }
    wlr_ext_foreign_toplevel_list_v1* extForeignToplevelList() const { return m_extForeignToplevelList; }
    wlr_ext_workspace_manager_v1* workspaceManager() const { return m_workspaceManager; }
    wlr_gamma_control_manager_v1* gammaManager() const { return m_gammaManager; }
    wlr_pointer_constraints_v1* pointerConstraints() const { return m_pointerConstraints; }
    wlr_relative_pointer_manager_v1* relativePointerManager() const { return m_relativePointerManager; }
    wlr_pointer_gestures_v1* pointerGestures() const { return m_pointerGestures; }
    wlr_virtual_pointer_manager_v1* virtualPointerManager() const { return m_virtualPointerManager; }
    wlr_tablet_manager_v2* tabletManager() const { return m_tabletManager; }
    Gestures* gestures() const { return m_gestures.get(); }
    bool nested() const { return m_nested; }
    uint32_t modKey() const;
    std::string_view modKeyName() const;

    // Read-only iteration over the registries. These replace the friend list: callers can walk the registry without
    // reaching into Server's internals or being able to add to and remove from it.
    std::span<const std::unique_ptr<Output>> outputs() const { return m_outputs; }
    std::span<const std::unique_ptr<View>> views() const { return m_registry.all(); }
    ViewRegistry& registry() { return m_registry; }
    std::span<const std::unique_ptr<LayerSurface>> layerSurfaces() const { return m_layerSurfaces; }
    // Registers a view created for a new toplevel of either shell role.
    View& adoptView(std::unique_ptr<View> view);

    // Runs a parsed action, whether a keybind, hot corner, overview shortcut, or IPC request triggered it.
    bool executeAction(const Keybind& bind, std::string* error = nullptr, bool* cooldownBlocked = nullptr);
    bool cooldownAllows(const Keybind& bind);
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();
    // Record that something server-wide became stale. The work happens once, in a fixed order, at the top of the next
    // frame (see Output::flushDirty). Schedules a frame on every output, so recording is always enough.
    void markDirty(Dirty what);
    // Hand the pending set to the flush and clear it.
    [[nodiscard]] Dirty takeDirty() {
      const Dirty pending = m_dirty;
      m_dirty = Dirty::None;
      return pending;
    }
    void relayoutBanner();
    // A pointer press at (lx, ly): cancels a visible quit confirmation (the press still reaches what it hit) and hides
    // the config banner when the press lands on it. Returns true when the press is consumed.
    bool dismissOverlaysForPress(double lx, double ly);
    // Hides the cheatsheet if it is visible; returns whether it was.
    bool hideCheatsheet();
    bool cheatsheetVisible() const;
    bool quitConfirmVisible() const;
    // Whether the quit confirmation or the cheatsheet is up.
    bool modalOverlayVisible() const { return quitConfirmVisible() || cheatsheetVisible(); }
    // Name of the first compositor overlay on screen (config banner, cheatsheet, quit confirmation), or nullptr.
    const char* visibleOverlayName() const;
    void relayoutCheatsheet();
    void relayoutQuitConfirm();
    void spawn(
        const char* command, const char* description = nullptr, bool withActivationToken = false, bool floating = false
    );
    void completeIpcLaunch(std::string_view tokenName, pid_t pid);
    void handleConfigReload(const ConfigReloadResult& result);
    // Re-evaluate application idle inhibitors after a surface's presentation
    // visibility changes.
    void updateIdleInhibit();
    // Re-derive every toplevel's suspended state once the current dispatch settles, so a transition that hides and
    // shows a window within one dispatch never reaches the client.
    void scheduleSuspensionSync();
    // True while `view`'s client must keep drawing although its frame is hidden: an overview card or a toplevel capture
    // draws its content off the shared scene, or a `background_render` rule asks for it.
    bool viewRenderedOffscreen(const View& view) const;
    // True while a live image-copy session reads `view`'s toplevel capture source.
    bool viewCaptured(const View& view) const;
    // Lock the next group on one physical keyboard, then synchronize matching
    // named layouts across the remaining keyboards.
    bool cycleKeyboardLayout();
    // A physical keyboard changed groups through real input. It becomes the
    // canonical source for IPC state and compatible keyboard synchronization.
    void keyboardLayoutChanged(Keyboard* origin);

    // The one way keyboard focus reaches a surface. Toplevels, layer-shell
    // surfaces and the lock screen all route through here so that
    // input.keyboard.track_layout sees every focus change. Bypass delivers the
    // enter through an active keyboard grab instead of letting the grab swallow it.
    enum class KeyboardGrab : uint8_t { Respect, Bypass };
    void notifyKeyboardEnter(wlr_surface* surface, KeyboardGrab grab = KeyboardGrab::Respect);
    void notifyKeyboardClearFocus();
    // Drop every keyboard's consumed-press bookkeeping, for transitions that
    // eat the matching releases.
    void forgetConsumedKeycodes();

    struct KeyboardLayoutState {
      std::vector<std::string> names;
      uint32_t currentIndex = 0;
    };
    // The canonical physical keyboard's layout vocabulary and effective group.
    // Nullopt when no configured physical keyboard exists.
    std::optional<KeyboardLayoutState> keyboardLayoutState() const;
    // systemd-localed's keymap, for keyboards whose config sets no XKB names. Empty when unused or unavailable.
    const XkbNames& systemKeymap() const { return m_systemKeymap; }
    // The keymap compiled from `names`, shared by every keyboard that resolves to the same names: a desk's keyboard
    // devices (consumer control, system control, mouse-with-keys nodes) otherwise each compile and keep a copy. Returns
    // a new reference the caller unrefs, or null when the names do not compile.
    xkb_keymap* compileKeymap(const XkbNames& names);
    void notifyKeyboardLayoutIpc();
    void notifyOverviewChanged();
    void notifySubmapChanged();
    // Paced windows-event notification: one snapshot per interval (see EventPacer), however many window-list-relevant
    // changes happened.
    void scheduleIpcWindowsEvent();
    // Same pacing for the workspace list: layout mode, activation, names and membership all land in one payload,
    // so a switch that renames, reindexes and reactivates emits once.
    void scheduleIpcWorkspacesEvent();
    // Same pacing for the layer-shell surface list.
    void scheduleIpcLayersEvent();
    // Same pacing for the output list.
    void scheduleIpcOutputsEvent();

    // Focus lives in FocusManager; these forward so call sites that already
    // hold a Server do not need a second reference.
    void focusView(View* view, FocusReason reason = FocusReason::Startup) { m_focus.focusView(view, reason); }
    void xwaylandHintsChanged(View* view) { m_focus.xwaylandHintsChanged(view); }
    void restoreActivatedViewKeyboardFocus() { m_focus.restoreActivatedViewKeyboardFocus(); }
    void noteSeatHandoffToLayer(View* from) { m_focus.noteSeatHandoffToLayer(from); }
    View* viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer = nullptr) {
      return m_focus.viewAt(lx, ly, surface, sx, sy, layer);
    }
    std::optional<SsdFrameHit> ssdFrameAt(double lx, double ly) const { return m_focus.ssdFrameAt(lx, ly); }
    std::optional<Keybind> handleKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers);
    // Match the selected trigger phase without dispatching, respecting lock and keyboard inhibition permissions.
    const Keybind* matchKeybind(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, bool onRelease = false) const;
    // Mouse matching respects lock permissions but is unaffected by keyboard shortcut inhibition.
    const Keybind* matchMouseBind(uint32_t button, uint32_t modifiers, bool onRelease = false) const;
    bool releaseBindAllowed(const Keybind& bind) const;
    PendingReleases& pendingReleases() { return m_pendingReleases; }
    // Dispatch only after the release has been delivered/consumed and its interactive grab has ended. An action that
    // would confirm the visible dialog is skipped: only presses confirm.
    void executeReleaseBind(const void* source, uint32_t code);
    // Whether `action` confirms the visible confirmation dialog.
    bool confirmsVisibleDialog(KeybindAction action) const;
    // Combined state across independent keyboard devices. Media and brightness
    // keys commonly come from a device separate from held modifiers. An input
    // method's mirrored keyboard is not independent and is excluded.
    uint32_t keyboardModifiers(bool includeCaptured = false) const;
    bool keyboardShortcutsInhibited() const;
    bool toggleKeyboardShortcutsInhibit();
    // Reconcile existing client inhibitors after a window's rule or the user's override changes.
    void refreshKeyboardShortcutsInhibitors();
    bool handleWheelBind(WheelDirection direction, uint32_t modifiers);
    // Null when no bind matched or its action declined. A throttled bind still
    // returns its chord so the caller can consume the press.
    std::optional<Keybind> handleMouseBind(uint32_t button, uint32_t modifiers, bool* actionExecuted = nullptr);
    bool handleVtSwitch(uint32_t keysym, uint32_t modifiers);
    void armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers);
    // Other input cancels modifier-only binds; explicit release bindings stay armed.
    void cancelModifierTap() { m_pendingReleases.cancelForInput(); }
    void arrangeLayers(wlr_output* output);
    // Re-send every surface's output scale (views, layer surfaces, popups). Run after anything that changes an output's
    // scale or moves surfaces between outputs outside setWorkspace; the notifies dedup, so extra calls are cheap.
    void refreshSurfaceScales();
    // Re-evaluate each output's policy after keyboard focus or a dynamic window rule changes.
    void refreshOutputPolicies();
    wlr_output* preferredOutput() const;
    Output* outputFromWlr(wlr_output* output) const;
    Output* outputFromName(const std::string& name) const;
    // Named workspaces on enabled outputs, with native local names taking precedence over displaced ones. A qualifier
    // for an unavailable output identifies a displaced workspace's original output; positions remain output-local.
    [[nodiscard]] std::expected<Workspace*, std::string> resolveNamedWorkspace(
        std::string_view name, WorkspaceGroup* preferred = nullptr, std::string_view output = {}
    ) const;
    // Acquire a temporary destination for an absent workspace, including when a scratchpad return outlives its refuge.
    Workspace* displacedWorkspaceDestination(
        const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded = nullptr
    );
    wlr_box usableAreaAt(double lx, double ly) const;
    void updateOutputManagerConfig();
    // Change logical desktop membership through the same atomic transaction as
    // wlr-output-management. Unlike DPMS, this displaces and restores views.
    bool setOutputEnabled(Output& output, bool enabled);
    // Recompute the mapping for every tablet: focused window, focused output, named output, or full layout. Called at
    // the start of every tablet event so dynamic targets reflect current focus without signal hooks.
    void remapTablets();
    // Recompute the mapping for every touch device. Called on every touch down so a hotplugged or reconfigured target
    // output applies to the next touch sequence without signal hooks.
    void remapTouches();
    // The tablet-v2 handle for a wlroots tablet, or nullptr when unknown.
    wlr_tablet_v2_tablet* tabletV2FromWlr(const wlr_tablet* tablet) const;

    // Create and destroy headless outputs at runtime, which is how a test drives a monitor being unplugged and coming
    // back. `mode` sizes the new output and paces its frames; without one it starts at 1280x720. Returns the new
    // output's name, or an empty string with `error` set.
    std::string createHeadlessOutput(const std::string& name, std::optional<OutputMode> mode, std::string* error);
    bool destroyOutput(const std::string& name, std::string* error);

    void removeOutput(Output* output);
    void reassignOutputViews(Output* source, Output* destination);
    void scheduleDisplacedViewRestore();
    void rememberKeyboardInputSource(Keyboard& keyboard);
    void refreshKeyboardLeds();
    bool syncingKeyboardLocks() const;
    void removeKeyboard(Keyboard* keyboard);
    void removeView(View* view);
    void removeLayerSurface(LayerSurface* layerSurface, wlr_output* output);
    void removeSessionLock(SessionLock* lock);
    void activateSessionLock(SessionLock* lock);
    void unlockSession();
    void raiseLockTree();
    void updateLockBlank();
    void updateBackdrop();
    // Continuations such as releases and repeats still reset the idle timer, but only a new press or motion may wake
    // outputs that were powered off through a DPMS action.
    void notifyIdleActivity();
    void notifyInputActivity();
    // Input wake applies only when every configured output is powered off. A named DPMS action therefore remains in
    // effect while another configured output is still awake.
    void wakeDpmsOutputs();
    void refocus() { m_focus.refocus(); }
    void refocus(Output* preferred) { m_focus.refocus(preferred); }
    void refocusExplicit(Output* preferred) { m_focus.refocusExplicit(preferred); }
    void refreshLayerFocus(Output* output) { m_focus.refreshLayerFocus(output); }
    void reconcileDynamicWorkspaces();
    void clearKeyboardFocus() { m_focus.clearKeyboardFocus(); }
    void deactivateViews(View* except = nullptr) { m_focus.deactivateViews(except); }
    LayerSurface* exclusiveKeyboardLayer() const { return m_focus.exclusiveKeyboardLayer(); }
    // Lets a caller other than View's own close animation drive the snapshot with its own duration/curve/style.
    struct CloseSnapshotOverrides {
      int durationMs = 0;
      AnimationCurve curve{.easing = Easing::EaseOutCubic};
      std::string style = "fade";
      double scale = 0.8;
      AnimationEvent event = AnimationEvent::WindowsOut;
      // Show the captured frame unchanged, without any lifecycle, until releaseCloseSnapshot or kMaxCloseHoldMs.
      bool held = false;
    };
    // `content` is the subtree holding the copied buffers (pass `tree` when there is no separate content tree). A
    // positive `box` clips that subtree to the captured content extent. Returns kInvalidCloseSnapshot when the snapshot
    // is dropped.
    [[nodiscard]] CloseSnapshotId animateCloseSnapshot(
        Output* output, wlr_scene_tree* tree, wlr_scene_tree* content, std::vector<BorderSnapshot> borders,
        const wlr_box& box, std::optional<CloseSnapshotOverrides> overrides = std::nullopt, ShadowSnapshot shadow = {},
        int topExtension = 0
    );
    // Place a snapshot's captured box at a canvas origin in output-root coordinates, or hide it while its workspace
    // is not showing.
    void presentCloseSnapshot(CloseSnapshotId id, int canvasX, int canvasY, bool visible);
    // Fold an owner's fade (a scratchpad's backdrop) into a snapshot's opacity, relative to the fade its capture
    // already baked in. A reaped id is a no-op.
    void setCloseSnapshotFade(CloseSnapshotId id, float fade);
    // Record the owner's fade at capture time, so later fades restore what the capture froze instead of attenuating it
    // a second time. A reaped id is a no-op.
    void setCloseSnapshotFadeReference(CloseSnapshotId id, float reference);
    // Move a snapshot's trees under `parent`, keeping its canvas coordinates. Used when the owner's tree is about to
    // be destroyed.
    void reparentCloseSnapshot(CloseSnapshotId id, wlr_scene_tree* parent);
    // False once the snapshot has been reaped.
    bool closeSnapshotAlive(CloseSnapshotId id) const;
    // End a held snapshot; it is reaped at the end of the current animation tick.
    void releaseCloseSnapshot(CloseSnapshotId id);

  private:
    friend class EisInput;
    void requestInputEmulation(uint64_t id, std::string_view name);
    void cancelInputEmulation(uint64_t id);
    void requestInputCapture(uint64_t id, std::string_view name, uint32_t persistMode);
    void cancelInputCapture(uint64_t id);
    void inputCaptureStateChanged(bool active);
    void requestGlobalShortcuts(uint64_t id, std::string_view application, const GlobalShortcutBind& bind);
    void cancelGlobalShortcuts(uint64_t id);
    static void onSessionActive(wl_listener* listener, void* data);
    void updateDrmLeaseState();
    friend class Output;

    bool requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error);

    static void
    onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message);
    static void onNewOutput(wl_listener* listener, void* data);
    static void onNewInput(wl_listener* listener, void* data);
    static void onNewXdgToplevel(wl_listener* listener, void* data);
    static void onSetXdgToplevelTag(wl_listener* listener, void* data);
    static void onNewXdgDialog(wl_listener* listener, void* data);
    static void onNewXdgPopup(wl_listener* listener, void* data);
    static void onNewXdgDecoration(wl_listener* listener, void* data);
    static void onNewLegacyDecoration(wl_listener* listener, void* data);
    static void onNewLayerSurface(wl_listener* listener, void* data);
    static void onNewSessionLock(wl_listener* listener, void* data);
    static void onNewPointerConstraint(wl_listener* listener, void* data);
    static void onNewVirtualKeyboard(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardKeymap(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardDestroy(wl_listener* listener, void* data);
    static void onNewVirtualPointer(wl_listener* listener, void* data);
    static void onVirtualPointerDestroy(wl_listener* listener, void* data);
    static void onNewIdleInhibitor(wl_listener* listener, void* data);
    static void onIdleInhibitorDestroy(wl_listener* listener, void* data);
    static void onNewShortcutsInhibitor(wl_listener* listener, void* data);
    bool clientShortcutsInhibitAllowed(wlr_surface* surface) const;
    static void onShortcutsInhibitorDestroy(wl_listener* listener, void* data);
    static void onNewImageCopySession(wl_listener* listener, void* data);
    static void onImageCopySessionDestroy(wl_listener* listener, void* data);
    void refreshCaptureRuleEffects(const wlr_ext_image_capture_source_v1* source);
    void refreshScreenCastEffect(wlr_output* output);
    static void onNewActivationToken(wl_listener* listener, void* data);
    static void onActivationTokenDestroy(wl_listener* listener, void* data);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onWorkspaceCommit(wl_listener* listener, void* data);
    static void onSetGamma(wl_listener* listener, void* data);
    static void onPointerDestroy(wl_listener* listener, void* data);
    static void onTouchDestroy(wl_listener* listener, void* data);
    static void onTabletDestroy(wl_listener* listener, void* data);
    static void onTabletPadDestroy(wl_listener* listener, void* data);
    static void onTabletPadButton(wl_listener* listener, void* data);
    static void onTabletPadRing(wl_listener* listener, void* data);
    static void onTabletPadStrip(wl_listener* listener, void* data);
    static void onPadKeyboardFocusChange(wl_listener* listener, void* data);
    static void onSwitchDestroy(wl_listener* listener, void* data);
    static void onSwitchToggle(wl_listener* listener, void* data);
    static void onOutputManagerApply(wl_listener* listener, void* data);
    static void onOutputManagerTest(wl_listener* listener, void* data);
    static void onOutputLayoutChange(wl_listener* listener, void* data);
    static void onToplevelCaptureRequest(wl_listener* listener, void* data);
    static void onRendererLost(wl_listener* listener, void* data);
    static void onRendererRecoveryIdle(void* data);
    static int onBackgroundFrameTimer(void* data);
    static int onBackgroundRenderTimer(void* data);
    // Arms the background-render tick for the fastest refresh among hidden `background_render` windows, or disarms it
    // when there are none.
    void armBackgroundRenderTimer();
    static int onStartupRulesTimer(void* data);
    static int onTerminateSignal(int signal, void* data);
    static void onLayerKeyboardFocusChange(wl_listener* listener, void* data);
    static void onDisplacedRestoreIdle(void* data);
    static void onSuspensionSyncIdle(void* data);

    void trackActivationToken(
        wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid = 0, bool launchFloating = false
    );
    void assignLaunchOriginFromEnvironment(View& view);
    bool claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token);

    void addOutput(wlr_output* output);
    void addKeyboard(wlr_input_device* device);
    struct PendingVirtualKeyboard {
      Server* server = nullptr;
      wlr_keyboard* keyboard = nullptr;
      wl_listener keymap{};
      wl_listener destroy{};
    };
    static void destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending);
    void syncKeyboardLayout(Keyboard* source);
    // Restore a remembered named layout through a compatible physical keyboard.
    bool setKeyboardLayout(std::string_view layout);
    void addPointer(wlr_input_device* device);
    void addTouch(wlr_input_device* device);
    struct TabletDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet* v2 = nullptr;
      wl_listener destroy{};
    };
    struct TabletPadDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet_pad* v2 = nullptr;
      // The tablet this pad is paired with for enter/leave delivery; may be null.
      TabletDevice* tablet = nullptr;
      // Surface currently sent pad enter; the paired tablet's focused surface.
      wlr_surface* enteredSurface = nullptr;
      wl_listener destroy{};
      wl_listener button{};
      wl_listener ring{};
      wl_listener strip{};
    };
    void addTablet(wlr_input_device* device);
    void addTabletPad(wlr_input_device* device);
    struct SwitchDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      std::optional<LidStateCoordinator::SourceId> lidSource;
      wl_listener destroy{};
      wl_listener toggle{};
    };
    void addSwitch(wlr_input_device* device);
    void scheduleLidStateReconcile();
    void reconcileLidState();
    static void onLidStateReconcileIdle(void* data);
    void applyTabletConfig(TabletDevice& tablet);
    void applyTabletPadConfig(TabletPadDevice& pad);
    void pairTabletPads();
    // The output holding keyboard focus, or nullptr when focus is not on any
    // output (no surface, or an unmapped workspace).
    Output* focusedOutput() const;
    void updateSeatCapabilities();
    void beginSessionLock(wlr_session_lock_v1* lock);
    void recreateRenderer();
    void applyConfig(const ConfigEffects& effects);
    // Recompile every keyboard's keymap from the current config and system keymap.
    void applyKeyboardConfig();
    // Re-read the system keymap when the config uses it; true when it changed.
    bool refreshSystemKeymap();
    void showConfigDiagnostics();
    void clearNormalFocus() { m_focus.clearNormalFocus(); }
    void setLockBlankEnabled(bool enabled);
    void handleWorkspaceCommit(void* data);
    Workspace* workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const;
    bool applyOutputManagerConfig(wlr_output_configuration_v1* config, bool testOnly);
    bool commitOutputEnabled(Output& target, bool enabled);
    bool initialOutputEnabled(const Output& output);
    void rememberOutputEnableOverride(const Output& output, bool enabled);
    void restoreDisplacedViews();
    void refreshDisplacedWorkspace(Workspace& workspace);
    WorkspaceGroup* workspaceGroupFromHandle(wlr_ext_workspace_group_handle_v1* handle) const;

    struct IdleInhibitorWatch {
      Server* server = nullptr;
      wl_listener destroy{};
    };
    struct ShortcutsInhibitorWatch {
      Server* server = nullptr;
      wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
      // Preserve the user's manual deactivation while a rule temporarily prevents client inhibition.
      bool requestedActive = true;
      wl_listener destroy{};
    };
    struct ImageCopySessionWatch {
      Server* server = nullptr;
      // Owned by wlroots; freed at the end of session_destroy, after the destroy
      // signal has been emitted. This listener runs during that emission and erases
      // the watch, so the pointer stays valid for every use below.
      wlr_ext_image_copy_capture_session_v1* session = nullptr;
      // Identity only; never dereferenced, so output teardown order cannot dangle.
      wlr_output* output = nullptr;
      wl_listener destroy{};
    };
    struct PointerDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };
    struct TouchDevice {
      Server* server = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };
    void applyTouchConfig(TouchDevice& touch);
    struct VirtualPointerDevice {
      Server* server = nullptr;
      wlr_virtual_pointer_v1* vpointer = nullptr;
      wl_listener destroy{};
    };
    struct ActivationTokenWatch {
      Server* server = nullptr;
      std::chrono::steady_clock::time_point createdAt;
      bool compositorIssued = false;
      bool inputBacked = false;
      bool pointerBacked = false;
      bool launchClaimed = false;
      bool launchFloating = false;
      pid_t launchPid = 0;
      std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace;
      std::string launchScratchpad;
      std::string tokenName;
      std::string launchOutputName;
      std::string launchWorkspaceId;
      wl_listener destroy{};
    };

    wl_display* m_display = nullptr;
    wl_protocol_logger* m_protocolLogger = nullptr;
    std::unique_ptr<BackendManager> m_backendManager;
    std::unique_ptr<DrmLeaseManager> m_drmLeaseManager;
    wlr_backend* m_backend = nullptr;
    wlr_session* m_session = nullptr;
    wl_listener m_sessionActive{};
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
    wlr_compositor* m_compositor = nullptr;
    wlr_output_layout* m_outputLayout = nullptr;
    wlr_scene* m_scene = nullptr;
    wlr_content_type_manager_v1* m_contentTypeManager = nullptr;
    wlr_security_context_manager_v1* m_securityContextManager = nullptr;
    std::unique_ptr<ColorManager> m_colorManager;
    std::unique_ptr<CaptureScaleProtocol> m_captureScaleProtocol;
    std::unique_ptr<DmabufImplicitBarrier> m_dmabufImplicitBarrier;
    std::unique_ptr<BackgroundEffectManager> m_backgroundEffect;
    std::unique_ptr<SyncobjAcquireBarrier> m_syncobjAcquireBarrier;
    std::unique_ptr<SyncobjUnmapRelease> m_syncobjUnmapRelease;
    std::unique_ptr<SyncobjSupersededRelease> m_syncobjSupersededRelease;
    EffectRegistry m_effects;
    EffectSelection m_effectSelection;
    EffectSlot m_cursorEffectSlot;
    unsigned m_outputFrameDepth = 0;
    wlr_scene_output_layout* m_sceneLayout = nullptr;
    wlr_xdg_shell* m_xdgShell = nullptr;
    wlr_xdg_toplevel_tag_manager_v1* m_xdgToplevelTagManager = nullptr;
    wlr_xdg_decoration_manager_v1* m_xdgDecorationManager = nullptr;
    wlr_server_decoration_manager* m_serverDecorationManager = nullptr;
    wlr_layer_shell_v1* m_layerShell = nullptr;
    wlr_foreign_toplevel_manager_v1* m_foreignToplevelManager = nullptr;
    wlr_ext_foreign_toplevel_list_v1* m_extForeignToplevelList = nullptr;
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1* m_toplevelCaptureSourceManager = nullptr;
    wlr_tearing_control_manager_v1* m_tearingControlManager = nullptr;
    wlr_ext_workspace_manager_v1* m_workspaceManager = nullptr;
    wlr_session_lock_manager_v1* m_sessionLockManager = nullptr;
    wlr_pointer_constraints_v1* m_pointerConstraints = nullptr;
    wlr_relative_pointer_manager_v1* m_relativePointerManager = nullptr;
    wlr_pointer_gestures_v1* m_pointerGestures = nullptr;
    wlr_virtual_keyboard_manager_v1* m_virtualKeyboardManager = nullptr;
    wlr_virtual_pointer_manager_v1* m_virtualPointerManager = nullptr;
    wlr_tablet_manager_v2* m_tabletManager = nullptr;
    wlr_idle_inhibit_manager_v1* m_idleInhibitManager = nullptr;
    wlr_keyboard_shortcuts_inhibit_manager_v1* m_shortcutsInhibitManager = nullptr;
    wlr_idle_notifier_v1* m_idleNotifier = nullptr;
    bool m_idleInhibited = false;
    wlr_xdg_activation_v1* m_xdgActivation = nullptr;
    wlr_gamma_control_manager_v1* m_gammaManager = nullptr;
    wlr_output_manager_v1* m_outputManager = nullptr;
    // Layout mutations emit synchronously. Hold manager publication until a
    // multi-output transaction has reached its final logical state.
    bool m_deferOutputManagerConfig = false;
    wlr_scene_tree* m_shellLayerTrees[kLayerCount]{};
    wlr_scene_tree* m_xdgTree = nullptr;
    wlr_scene_tree* m_scratchpadTree = nullptr;
    wlr_scene_tree* m_overviewBlurTree = nullptr;
    wlr_scene_tree* m_overviewTree = nullptr;
    wlr_scene_tree* m_dragTree = nullptr;
    wlr_scene_tree* m_dragIconTree = nullptr;
    wlr_scene_tree* m_effectLightTree = nullptr;
    wlr_scene_tree* m_fullscreenTree = nullptr;
    wlr_scene_tree* m_pinnedTree = nullptr;
    wlr_scene_tree* m_xwaylandUnmanagedTree = nullptr;
    wlr_scene_tree* m_imPopupTree = nullptr;
    wlr_scene_tree* m_lockTree = nullptr;
    wlr_scene_rect* m_lockBlank = nullptr;
    wlr_scene_rect* m_backdrop = nullptr;
    bool m_sessionLocked = false;
    // Name of the output that held keyboard focus when the session locked, so
    // unlocking restores focus there instead of wherever the cursor rests.
    // Empty when no window was focused or that output is gone.
    std::string m_lockFocusOutput;
    struct BindCooldown {
      std::string submap;
      uint32_t modifiers = 0;
      bool useMod = false;
      bool modifierOnly = false;
      bool onRelease = false;
      uint32_t keysym = 0;
      WheelDirection wheel{};
      uint32_t mouseButton = 0;
      std::chrono::steady_clock::time_point lastTriggered;
    };
    std::vector<BindCooldown> m_bindCooldowns;
    std::vector<std::string> m_activeSubmaps;
    // The last tick's instant: an output's earlier one is skipped, and several outputs can tick per vblank.
    double m_lastAnimTickMsec = 0;
    std::chrono::steady_clock::time_point m_startTime;

    // A fading copy of a closed window's scene tree. Owns that tree and destroys it once the fade completes.
    class CloseSnapshot : public Animatable {
    public:
      CloseSnapshot(
          Server& server, CloseSnapshotId id, Output* output, wlr_scene_tree* tree, wlr_scene_tree* content,
          std::vector<BorderSnapshot> borders, const wlr_box& box, int durationMs, const AnimationCurve& curve,
          std::string_view style, double scale, AnimationEvent event, ShadowSnapshot shadow, int topExtension, bool held
      );
      ~CloseSnapshot() override;

      CloseSnapshotId id() const { return m_id; }
      void release() { m_held = false; }
      // Place the captured box at a canvas origin in output-root coordinates, or hide it while its workspace is not
      // showing.
      void present(int canvasX, int canvasY, bool visible);
      // Fold the owner's fade into this snapshot's opacity, without touching its own timeline.
      void setPadFade(float fade);
      // The owner's fade at capture time, which the captured nodes already carry.
      void setFadeReference(float reference);
      // Reparent the snapshot and its shadow under `parent`, keeping their content above the shadow.
      void reparent(wlr_scene_tree* parent);

      AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
      bool tickAnimations(double nowMsec) override;
      bool hasActiveAnimations() const override { return m_held || m_alpha.animating() || m_slide.animating(); }
      bool animatesOn(const Output* output) const override { return m_output == output; }

    private:
      void applyPresentation();
      void applyShrink(int width, int height);
      // Push lifecycle alpha times the owner's fade into every captured node.
      void applyOpacity();
      // Recompute the owner's multiplier and push it, unless the snapshot is held as captured.
      void applyFade();

      Server* m_server = nullptr;
      CloseSnapshotId m_id = kInvalidCloseSnapshot;
      wlr_scene_tree* m_tree = nullptr;
      wlr_scene_tree* m_content = nullptr;
      Output* m_output = nullptr;
      AnimatedValue m_alpha;
      AnimationEvent m_event = AnimationEvent::WindowsOut;
      // Slide style: vertical offset of the whole snapshot, 0 to 80.
      AnimatedValue m_slide;
      wlr_box m_captured{};
      int m_canvasX = 0;
      int m_canvasY = 0;
      bool m_visible = true;
      // A snapshot under the output's background layer is part of the shared blur input until its final frame.
      bool m_blurBackground = false;
      // popin/zoom end scale; 1.0 = no shrink.
      double m_shrinkTo = 1.0;
      // Each copied buffer with its captured opacity, position and size relative to the content tree.
      struct Buffer {
        wlr_scene_buffer* node = nullptr;
        float baseOpacity = 1.0F;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
      };
      std::vector<Buffer> m_buffers;
      struct Rect {
        wlr_scene_rect* node = nullptr;
        std::array<float, 4> color{};
        wlr_box box{};
        int radius = 0;
      };
      std::vector<Rect> m_rects;
      struct Blur {
        wlr_scene_blur* node = nullptr;
        float baseAlpha = 1.0F;
        wlr_box box{};
        std::array<int, 4> radii{};
      };
      std::vector<Blur> m_blurs;
      int m_topExtension = 0;
      // A held snapshot stays as captured until released, or until kMaxCloseHoldMs after its first tick.
      bool m_held = false;
      std::optional<double> m_heldSinceMsec;
      std::vector<BorderSnapshot> m_borders;
      ShadowSnapshot m_shadow;
      bool m_retainedPersistent = false;
      bool m_retainedInPlace = false;
      bool m_retainedLight = false;
      int m_shadowWidth = 0;
      int m_shadowHeight = 0;
      wlr_box m_shadowHole{};
      // The owner's fade (a scratchpad backdrop) as last reported, and the fade its capture already carries. Their
      // ratio is the multiplier the capture needs to follow the owner without attenuating it twice.
      std::optional<float> m_padFade;
      float m_fadeReference = 1.0F;
      float m_fadeMultiplier = 1.0F;
    };
    // unique_ptr because the registry holds raw pointers to these: a vector of
    // values would move them out from under it on reallocation.
    std::vector<std::unique_ptr<CloseSnapshot>> m_closeSnapshots;
    CloseSnapshotId m_nextCloseSnapshotId = 1;
    std::vector<Animatable*> m_animatables;
    std::vector<Animatable*> m_animatablesScratch;

    std::unique_ptr<Seat> m_seat;
    std::unique_ptr<InputMethodRelay> m_inputMethodRelay;
    std::unique_ptr<Cursor> m_cursor;
    std::unique_ptr<Gestures> m_gestures;
    std::unique_ptr<SessionLock> m_sessionLock;
    std::unique_ptr<Overview> m_overview;
    std::unique_ptr<ScratchpadManager> m_scratchpadManager;
    std::unique_ptr<HintRect> m_insertHint;
    std::unique_ptr<ConfigWatcher> m_configWatcher;
    std::unique_ptr<Ipc> m_ipc;
    ScreenCastCommand m_screenCastCommand;
    std::optional<ScreenCastCommand> m_pendingScreenCastCommand;
    bool m_screenCastActive = false;
    bool m_screenCastDynamicConfirmed = false;
#ifdef UMBRIEL_HARNESS
    std::optional<uint64_t> m_frozenAnimationClockMsec;
    int64_t m_animationClockOffsetMsec = 0;
#endif
    wlr_scene_tree* m_bannerTree = nullptr;
    std::unique_ptr<ConfigBanner> m_configBanner;
    wlr_scene_tree* m_cheatsheetTree = nullptr;
    std::unique_ptr<Cheatsheet> m_cheatsheet;
    wlr_scene_tree* m_quitConfirmTree = nullptr;
    std::unique_ptr<QuitConfirm> m_quitConfirm;

    bool m_nested = false;
    bool m_stopping = false;
    bool m_applicationScopesRequired = false;
    bool m_sessionShutdownAvailable = false;
    bool m_sessionExitRequested = false;
    int m_sessionExitResultFd = -1;
    wl_event_source* m_sessionExitResultSource = nullptr;
    std::string m_socketName;
    std::string m_systemdRunExecutable;
    std::string m_systemctlExecutable;
    std::string m_dinitControlCommand;
    std::string m_applicationScopePartOfProperty;
    std::string m_applicationScopeBindsToProperty;
    std::string m_applicationScopeAfterProperty;
    SystemdControlEnvironment m_systemdControlEnvironment;
    ApplicationScopeEnvironmentArguments m_applicationScopeEnvironmentArguments;
    uint64_t m_nextApplicationScopeId = 1;

    std::unique_ptr<Xwayland> m_xwayland;
    std::unique_ptr<EisInput> m_eisInput;
    std::unique_ptr<InputCapture> m_inputCapture;
    std::unique_ptr<GlobalShortcuts> m_globalShortcuts;
    uint64_t m_pendingGlobalShortcutsId = 0;
    uint64_t m_pendingCaptureId = 0;
    uint32_t m_inputCaptureCapabilities = 0;
    uint64_t m_pendingInputId = 0;
    std::string m_pendingInputName;
    std::unordered_set<std::string> m_allowedInputNames;
    std::unordered_set<std::string> m_deniedInputNames;
    wl_event_source* m_backgroundFrameTimer = nullptr;
    // Paces hidden `background_render` windows at their output's refresh rate; disarmed while none is hidden.
    wl_event_source* m_backgroundRenderTimer = nullptr;
    // One-shot refresh when dynamic startup rules expire.
    wl_event_source* m_startupRulesTimer = nullptr;
    wl_event_source* m_lidStateReconcileIdle = nullptr;
    wl_event_source* m_displacedRestoreIdle = nullptr;
    wl_event_source* m_suspensionSyncIdle = nullptr;
    // Coalesces renderer-loss notifications until their signal dispatch and
    // active render calls have unwound.
    wl_event_source* m_rendererRecoveryIdle = nullptr;
    struct DisplacedWorkspaceSelection {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
    };
    // Output objects do not survive physical hotplug, so selected workspaces
    // wait here until the output with the same stable name returns.
    std::vector<DisplacedWorkspaceSelection> m_displacedWorkspaceSelections;
    // Name to give the next output the backend hands over, set while createHeadlessOutput is adding one.
    std::string m_pendingOutputName;
    // SIGINT / SIGTERM, delivered on the event loop rather than in a signal
    // handler, so shutdown runs ordinary code instead of async-signal-safe code.
    wl_event_source* m_signalSources[2]{};

    wl_listener m_clientCreated{};
    wl_listener m_newOutput{};
    wl_listener m_newInput{};
    wl_listener m_newXdgToplevel{};
    wl_listener m_setXdgToplevelTag{};
    wl_listener m_newXdgDialog{};
    wl_listener m_newXdgPopup{};
    wl_listener m_newXdgDecoration{};
    wl_listener m_newLegacyDecoration{};
    wl_listener m_newLayerSurface{};
    wl_listener m_newSessionLock{};
    wl_listener m_newPointerConstraint{};
    wl_listener m_newVirtualKeyboard{};
    wl_listener m_newVirtualPointer{};
    wl_listener m_newIdleInhibitor{};
    wl_listener m_newShortcutsInhibitor{};
    wl_listener m_newImageCopySession{};
    // Live ext-image-copy-capture sessions, the cursor-metadata pacing gate reads them per output, then
    // per client, to find the cursor session attached to that output's source.
    std::vector<std::unique_ptr<ImageCopySessionWatch>> m_imageCopySessions;
    wl_listener m_newActivationToken{};
    wl_listener m_requestActivate{};
    wl_listener m_workspaceCommit{};
    wl_listener m_setGamma{};
    wl_listener m_outputManagerApply{};
    wl_listener m_outputManagerTest{};
    wl_listener m_outputLayoutChange{};
    wl_listener m_toplevelCaptureRequest{};
    wl_listener m_rendererLost{};
    wl_listener m_padKeyboardFocusChange{};
    // The IPC layer listing reports which layer surface holds the keyboard.
    wl_listener m_layerKeyboardFocusChange{};

    std::vector<std::unique_ptr<Output>> m_outputs;
    std::vector<std::unique_ptr<Keyboard>> m_keyboards;
    std::unique_ptr<KeyboardLeds> m_keyboardLeds;
    std::vector<std::unique_ptr<ShortcutsInhibitorWatch>> m_shortcutsInhibitors;
    ManualShortcutsInhibit m_manualShortcutsInhibit;
    SurfaceLayoutMemory m_surfaceLayouts;
    XkbNames m_systemKeymap;
    // Last keymap compileKeymap built and the names it came from. applyKeyboardConfig drops it so a reload reads the
    // XKB files again.
    XkbNames m_compiledKeymapNames;
    xkb_keymap* m_compiledKeymap = nullptr;
    Keyboard* m_keyboardLayoutSource = nullptr;
    Keyboard* m_keyboardInputSource = nullptr;
    PendingReleases m_pendingReleases;
    std::vector<std::unique_ptr<PointerDevice>> m_pointers;
    std::vector<std::unique_ptr<TouchDevice>> m_touchDevices;
    std::vector<std::unique_ptr<TabletDevice>> m_tabletDevices;
    std::vector<std::unique_ptr<TabletPadDevice>> m_tabletPads;
    LidStateCoordinator m_lidState;
    std::vector<std::unique_ptr<SwitchDevice>> m_switchDevices;
    std::vector<std::unique_ptr<VirtualPointerDevice>> m_virtualPointers;
    // Output-management choices are session state. Preserve them across
    // backend object recreation, without transferring a choice between
    // different identified monitors. An output-policy config reload clears
    // them.
    OutputEnableOverrides m_outputEnableOverrides;
    ConnectorHdrState m_connectorHdrState;
    Dirty m_dirty = Dirty::None;
    ViewRegistry m_registry;
    FocusManager m_focus{*this};
    std::vector<std::unique_ptr<LayerSurface>> m_layerSurfaces;
  };

} // namespace umbriel
