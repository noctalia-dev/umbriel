#pragma once
#include "config/value_parse.h"
#include "core/animation_clock.h"
#include "core/seat_focus.h"
#include "core/session_context.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/key_router.h"
#include "input/keyboards.h"
#include "input/pointer_devices.h"
#include "input/seat.h"
#include "input/shortcuts_inhibitors.h"
#include "input/switches.h"
#include "input/tablet_devices.h"
#include "input/text_input.h"
#include "input/touch_devices.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/border_rect.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_chrome.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/overlays.h"
#include "scene/scene_context.h"
#include "scene/scene_roots.h"
#include "scene/screenshot_selection.h"
#include "scene/surface_colors.h"
#include "scene/surface_shadow.h"
#include "server/action_dispatcher.h"
#include "server/application_launcher.h"
#include "server/capture_sessions.h"
#include "server/client_frames.h"
#include "server/client_policy.h"
#include "server/config_reload.h"
#include "server/display_gpu_allocators.h"
#include "server/effects.h"
#include "server/late.h"
#include "server/lock_controller.h"
#include "server/output_topology.h"
#include "server/permissions.h"
#include "server/screenshot.h"
#include "server/session_isolation.h"
#include "server/session_runtime.h"
#include "view/pointer_hold.h"
#include "view/registry.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace_inventory.h"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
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
struct wlr_foreign_toplevel_manager_v1;
struct wlr_idle_inhibit_manager_v1;
struct wlr_idle_notifier_v1;
struct wlr_input_device;
struct wlr_keyboard;
struct wlr_keyboard_shortcuts_inhibit_manager_v1;
struct wlr_keyboard_shortcuts_inhibitor_v1;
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
struct wlr_session;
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
struct wlr_xdg_toplevel_icon_manager_v1;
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

  // Longest a resizing reflow holds for its clients' redraw before it moves on without them.
  inline constexpr double kRedrawWaitMs = 150.0;

  struct Keybind;

  class ActionTargets;
  class Navigation;
  class BackendManager;
  class DrmLeaseManager;
  class FocusManager;
  class Xwayland;
  class ConfigWatcher;
  class ColorManager;
  class DmabufImplicitBarrier;
  class BackgroundEffectManager;
  class ShellMaterial;
  class SyncobjAcquireBarrier;
  class SyncobjBufferlessCommit;
  class SyncobjSupersededRelease;
  class SyncobjUnmapRelease;
  class Output;
  class Overview;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct DisplacedWorkspace;
  struct OutputIdentity;
  struct WorkspaceLaunchAnchor;
  class ScratchpadManager;
  class WorkspaceDisplacement;
  class Screenshots;
  class Activation;
  class Ipc;
  class CaptureScaleProtocol;
  class OutputRegionCaptureProtocol;
  class PointerWarpProtocol;
  class ToplevelIconProtocol;

  class Server {
  public:
    Server();
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(const char* startupCmd = nullptr);
    bool startGreeter(const char* executable);
    void run();
    void stop();
    SessionRuntime& runtime() { return m_runtime; }
    SessionState& sessionState() { return m_sessionState; }
    const SessionState& sessionState() const { return m_sessionState; }
    StateEvents& stateEvents() { return m_stateEvents; }
    SeatFocus& seatFocus() { return m_seatFocus; }
    const SeatFocus& seatFocus() const { return m_seatFocus; }

    wl_display* display() const { return m_display; }
    wlr_compositor* compositor() const { return m_compositor; }
    // Null when general.xwayland is off or the Xwayland server could not be created.
    Xwayland* xwayland() const { return m_xwayland.get(); }
    EisInput& eisInput() { return *m_eisInput; }
    InputCapture& inputCapture() { return *m_inputCapture; }
    GlobalShortcuts& globalShortcuts() { return *m_globalShortcuts; }
    wlr_backend* backend() const { return m_backend; }
    wlr_session* session() const { return m_session; }
    wlr_renderer* renderer() const { return m_renderer; }
    wlr_allocator* allocator() const { return m_allocator; }
    // Allocator for every output of a secondary GPU's backend, freed with that backend.
    // See createDisplayGpuAllocator for how it routes allocations.
    wlr_allocator* displayGpuAllocator(wlr_backend* outputBackend);
    wlr_scene* scene() const { return m_scene; }
    ContentType surfaceContentType(wlr_surface* surface) const;
    const ClientPolicy& clientPolicy() const { return *m_clientPolicy; }
    wlr_tearing_control_manager_v1* tearingControlManager() const { return m_tearingControlManager; }
    // True when any surface in the tree, subsurfaces included, carries the async tearing-control hint.
    bool surfaceTreeTearingAsync(wlr_surface* surface) const;
    ColorManager& colorManager() const { return *m_colorManager; }
    SurfaceColors& surfaceColors() { return m_surfaceColors; }
    BackgroundEffectManager* backgroundEffect() const { return m_backgroundEffect.get(); }
    ShellMaterial& shellMaterial() const { return *m_shellMaterial; }
    SceneRoots& sceneRoots() const { return *m_sceneRoots; }
    DesktopChrome& chrome() { return *m_chrome; }
    ScratchpadManager* scratchpadManager() { return m_scratchpadManager.alive() ? &*m_scratchpadManager : nullptr; }
    const ScratchpadManager* scratchpadManager() const {
      return m_scratchpadManager.alive() ? &*m_scratchpadManager : nullptr;
    }
    Overview* overview() { return m_overview.alive() ? &*m_overview : nullptr; }
    const Overview* overview() const { return m_overview.alive() ? &*m_overview : nullptr; }
    Overlays& overlays() { return *m_overlays; }
    Permissions& permissions() { return *m_permissions; }
    Activation& activation() const { return *m_activation; }
    Keyboards& keyboards() { return *m_keyboards; }
    // Creates the border light root once the scene exists, or destroys it and unregisters it from the scene.
    void setEffectLightLayer(bool present);
    wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }
    Seat* seat() { return m_seat.alive() ? &*m_seat : nullptr; }
    const Seat* seat() const { return m_seat.alive() ? &*m_seat : nullptr; }
    bool hasPopupGrab() const;
    Cursor* cursor() { return m_cursor.alive() ? &*m_cursor : nullptr; }
    const Cursor* cursor() const { return m_cursor.alive() ? &*m_cursor : nullptr; }
    EffectRegistry& effects() { return m_effects; }
    const EffectRegistry& effects() const { return m_effects; }
    EffectSelections& effectSelections() { return m_effectSelections; }
    const EffectSelections& effectSelections() const { return m_effectSelections; }
    // Nested callbacks can change focus/rules while rendering. Such changes
    // defer effect selection to the owning view's idle callback.
    bool handlingOutputFrame() const { return m_outputFrameDepth != 0; }
    void beginOutputFrame() { ++m_outputFrameDepth; }
    void endOutputFrame() { --m_outputFrameDepth; }

    AnimationClock& animations() { return m_animations; }
    const AnimationClock& animations() const { return m_animations; }
    CloseSnapshots& closeSnapshots() { return m_closeSnapshots; }
    // No animation is running, no workspace has an arrange waiting for the next frame, and every mapped window has
    // committed its latest configure.
    bool settled() const;
    Ipc* ipc() const { return m_ipc.get(); }
    LockController& lock() { return *m_lock; }
    const LockController& lock() const { return *m_lock; }
    Bindings& bindings() { return *m_bindings; }
    ActionDispatcher& actions() { return m_actions; }
    ShortcutsInhibitors& shortcutsInhibitors() { return *m_shortcutsInhibitors; }
    wlr_foreign_toplevel_manager_v1* foreignToplevelManager() const { return m_foreignToplevelManager; }
    wlr_ext_foreign_toplevel_list_v1* extForeignToplevelList() const { return m_extForeignToplevelList; }
    wlr_ext_workspace_manager_v1* workspaceManager() const { return m_workspaceManager; }
    wlr_gamma_control_manager_v1* gammaManager() const { return m_gammaManager; }
    Gestures* gestures() { return m_gestures.alive() ? &*m_gestures : nullptr; }
    bool nested() const { return m_nested; }
    uint32_t modKey() const;
    ToplevelIconProtocol* toplevelIconProtocol() const { return m_toplevelIconProtocol.get(); }

    DesktopOutputs& desktopOutputs() { return m_desktopOutputs; }
    const DesktopOutputs& desktopOutputs() const { return m_desktopOutputs; }
    // Read-only iteration over the registries. These replace the friend list: callers can walk the registry without
    // reaching into Server's internals or being able to add to and remove from it.
    OutputTopology& outputs() { return m_outputs; }
    const OutputTopology& outputs() const { return m_outputs; }
    std::span<const std::unique_ptr<View>> views() const { return m_registry.all(); }
    ViewRegistry& registry() { return m_registry; }
    // Registers a view created for a new toplevel of either shell role.
    View& adoptView(std::unique_ptr<View> view);

    Screenshots& screenshots() const { return *m_screenshots; }
    // The modal choice of an area, output or color, which input is handed to while it is up.
    ScreenshotSelection& screenshotSelection() { return *m_screenshotSelection; }
    ApplicationLauncher& launcher() { return *m_launcher; }
    ConfigReload& configReload() const { return *m_configReload; }
    ActionTargets& targets() const { return *m_targets; }
    Navigation& navigation() const { return *m_navigation; }
    // Re-evaluate application idle inhibitors after a surface's presentation
    // visibility changes.
    void updateIdleInhibit();
    FocusManager& focus() { return *m_focus; }
    PointerHold& pointerHold() { return m_pointerHold; }
    const PointerHold& pointerHold() const { return m_pointerHold; }
    const HitTest& hitTest() const { return *m_hitTest; }
    LayerSurfaces& layers() { return *m_layers; }
    const LayerSurfaces& layers() const { return *m_layers; }
    ClientFrames& clientFrames() { return m_clientFrames; }
    CaptureSessions& captureSessions() { return m_captureSessions; }
    const CaptureSessions& captureSessions() const { return m_captureSessions; }
    WorkspaceInventory& workspaceInventory() { return m_workspaceInventory; }
    const WorkspaceInventory& workspaceInventory() const { return m_workspaceInventory; }
    WorkspaceDisplacement& workspaceDisplacement() { return *m_displacement; }
    void removeView(View* view);
    // Offers leasable connectors only while the session can show them.
    void updateDrmLeaseState();

  private:
    SessionContext sessionContext();
    // Valid once the scene exists.
    SceneContext sceneContext();
    bool startBackend();
    void createScreenshots();
    OverviewHooks overviewHooks();
    void createInput(const Desktop& desktop);
    Cursor::Hooks cursorHooks();
    KeyRouter::Hooks keyRouterHooks();
    // Lets clients capture input and register shortcuts, once a session runs.
    void startInputSharing();
    void inputCaptureChanged(bool active, uint32_t capabilities);
    void addInputDevice(wlr_input_device* device);
    // Advertise keyboard and touch to clients when such devices exist.
    void updateSeatCapabilities();
    void destroyInput();
    static void onSessionActive(wl_listener* listener, void* data);

    static void
    onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message);
    static void onNewOutput(wl_listener* listener, void* data);
    static void onNewInput(wl_listener* listener, void* data);
    static void onNewXdgToplevel(wl_listener* listener, void* data);
    static void onSetXdgToplevelIcon(wl_listener* listener, void* data);
    static void onSetXdgToplevelTag(wl_listener* listener, void* data);
    static void onNewXdgDialog(wl_listener* listener, void* data);
    static void onNewXdgPopup(wl_listener* listener, void* data);
    static void onNewXdgDecoration(wl_listener* listener, void* data);
    static void onNewLegacyDecoration(wl_listener* listener, void* data);
    static void onNewIdleInhibitor(wl_listener* listener, void* data);
    static void onIdleInhibitorDestroy(wl_listener* listener, void* data);
    static void onWorkspaceCommit(wl_listener* listener, void* data);
    static void onSetGamma(wl_listener* listener, void* data);
    static void onRendererLost(wl_listener* listener, void* data);
    static void onRendererRecoveryIdle(void* data);
    static int onStartupRulesTimer(void* data);
    static int onTerminateSignal(int signal, void* data);
    static void onKeyboardFocusChange(wl_listener* listener, void* data);

    void recreateRenderer();
    ConfigReload::Hooks configReloadHooks();
    void showConfigDiagnostics();
    void handleWorkspaceCommit(void* data);
    Workspace* workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const;
    WorkspaceGroup* workspaceGroupFromHandle(wlr_ext_workspace_group_handle_v1* handle) const;

    struct IdleInhibitorWatch {
      Server* server = nullptr;
      wl_listener destroy{};
    };

    SessionState m_sessionState;
    StateEvents m_stateEvents;
    SeatFocus m_seatFocus;
    // First, so that client resources destroyed with the display can still reach the capture protocol.
    Late<ScreenshotSelection> m_screenshotSelection;
    std::unique_ptr<Screenshots> m_screenshots;
    wl_display* m_display = nullptr;
    wl_protocol_logger* m_protocolLogger = nullptr;
    std::unique_ptr<BackendManager> m_backendManager;
    std::unique_ptr<DrmLeaseManager> m_drmLeaseManager;
    wlr_backend* m_backend = nullptr;
    wlr_session* m_session = nullptr;
    wl_listener m_sessionActive{};
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
    DisplayGpuAllocators m_displayGpuAllocators;
    wlr_compositor* m_compositor = nullptr;
    wlr_scene* m_scene = nullptr;
    wlr_content_type_manager_v1* m_contentTypeManager = nullptr;
    SurfaceColors m_surfaceColors;
    std::unique_ptr<ColorManager> m_colorManager;
    std::unique_ptr<CaptureScaleProtocol> m_captureScaleProtocol;
    std::unique_ptr<OutputRegionCaptureProtocol> m_outputRegionCaptureProtocol;
    std::unique_ptr<PointerWarpProtocol> m_pointerWarpProtocol;
    std::unique_ptr<ToplevelIconProtocol> m_toplevelIconProtocol;
    std::unique_ptr<DmabufImplicitBarrier> m_dmabufImplicitBarrier;
    std::unique_ptr<BackgroundEffectManager> m_backgroundEffect;
    std::unique_ptr<ShellMaterial> m_shellMaterial;
    std::unique_ptr<SyncobjBufferlessCommit> m_syncobjBufferlessCommit;
    std::unique_ptr<SyncobjAcquireBarrier> m_syncobjAcquireBarrier;
    std::unique_ptr<SyncobjUnmapRelease> m_syncobjUnmapRelease;
    std::unique_ptr<SyncobjSupersededRelease> m_syncobjSupersededRelease;
    EffectRegistry m_effects;
    EffectSelections m_effectSelections{*this};
    unsigned m_outputFrameDepth = 0;
    wlr_scene_output_layout* m_sceneLayout = nullptr;
    wlr_xdg_shell* m_xdgShell = nullptr;
    wlr_xdg_toplevel_icon_manager_v1* m_xdgToplevelIconManager = nullptr;
    wlr_xdg_toplevel_tag_manager_v1* m_xdgToplevelTagManager = nullptr;
    wlr_xdg_decoration_manager_v1* m_xdgDecorationManager = nullptr;
    wlr_server_decoration_manager* m_serverDecorationManager = nullptr;
    wlr_foreign_toplevel_manager_v1* m_foreignToplevelManager = nullptr;
    wlr_ext_foreign_toplevel_list_v1* m_extForeignToplevelList = nullptr;
    wlr_tearing_control_manager_v1* m_tearingControlManager = nullptr;
    wlr_ext_workspace_manager_v1* m_workspaceManager = nullptr;
    AnimationClock m_animations;
    CloseSnapshots m_closeSnapshots;
    ClientFrames m_clientFrames{*this};
    CaptureSessions m_captureSessions{*this};
    DesktopOutputs m_desktopOutputs;
    WorkspaceInventory m_workspaceInventory;
    OutputTopology m_outputs{*this};
    wlr_idle_inhibit_manager_v1* m_idleInhibitManager = nullptr;
    wlr_idle_notifier_v1* m_idleNotifier = nullptr;
    bool m_idleInhibited = false;
    std::unique_ptr<Activation> m_activation;
    wlr_gamma_control_manager_v1* m_gammaManager = nullptr;
    std::unique_ptr<SceneRoots> m_sceneRoots;
    std::unique_ptr<ClientPolicy> m_clientPolicy;
    Late<SessionIsolation> m_isolation;
    Late<LockController> m_lock;

    ActionDispatcher m_actions{*this};
    Late<InputActivity> m_inputActivity;
    Late<InputCapture> m_inputCapture;
    Late<ShortcutsInhibitors> m_shortcutsInhibitors;
    Late<Bindings> m_bindings;
    Late<GlobalShortcuts> m_globalShortcuts;
    Late<Seat> m_seat;
    Late<InputMethodRelay> m_inputMethodRelay;
    Late<Cursor> m_cursor;
    Late<Gestures> m_gestures;
    Late<EisInput> m_eisInput;
    Late<KeyRouter> m_keyRouter;
    Late<Keyboards> m_keyboards;
    Late<PointerDevices> m_pointers;
    Late<TouchDevices> m_touchDevices;
    Late<TabletDevices> m_tabletDevices;
    Late<Switches> m_switches;
    Late<Overview> m_overview;
    Late<ScratchpadManager> m_scratchpadManager;
    std::unique_ptr<WorkspaceDisplacement> m_displacement;
    std::unique_ptr<ConfigWatcher> m_configWatcher;
    std::unique_ptr<Ipc> m_ipc;
    Late<Overlays> m_overlays;
    Late<DesktopChrome> m_chrome;
    Late<Permissions> m_permissions;

    bool m_nested = false;
    SessionRuntime m_runtime;
    Late<ApplicationLauncher> m_launcher;
    std::unique_ptr<ConfigReload> m_configReload;
    std::unique_ptr<ActionTargets> m_targets;
    std::unique_ptr<Navigation> m_navigation;

    std::unique_ptr<Xwayland> m_xwayland;
    // One-shot refresh when dynamic startup rules expire.
    wl_event_source* m_startupRulesTimer = nullptr;
    // Coalesces renderer-loss notifications until their signal dispatch and
    // active render calls have unwound.
    wl_event_source* m_rendererRecoveryIdle = nullptr;
    // SIGINT / SIGTERM, delivered on the event loop rather than in a signal
    // handler, so shutdown runs ordinary code instead of async-signal-safe code.
    wl_event_source* m_signalSources[2]{};

    wl_listener m_newOutput{};
    wl_listener m_newInput{};
    wl_listener m_newXdgToplevel{};
    wl_listener m_setXdgToplevelIcon{};
    wl_listener m_setXdgToplevelTag{};
    wl_listener m_newXdgDialog{};
    wl_listener m_newXdgPopup{};
    wl_listener m_newXdgDecoration{};
    wl_listener m_newLegacyDecoration{};
    wl_listener m_newIdleInhibitor{};
    wl_listener m_workspaceCommit{};
    wl_listener m_setGamma{};
    wl_listener m_rendererLost{};
    // Keyboard focus drives the IPC layer listing.
    wl_listener m_keyboardFocusChange{};

    ViewRegistry m_registry;
    Late<FocusManager> m_focus;
    Late<HitTest> m_hitTest;
    PointerHold m_pointerHold;
    Late<LayerSurfaces> m_layers;
  };

} // namespace umbriel
