#pragma once
#include "config/change.h"
#include "config/value_parse.h"
#include "core/animation_clock.h"
#include "core/dirty.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "layer/layer_surfaces.h"
#include "output/session_handoff.h"
#include "overview/overview.h"
#include "scene/border_rect.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/scene_roots.h"
#include "scene/surface_shadow.h"
#include "server/application_launcher.h"
#include "server/bindings.h"
#include "server/capture_sessions.h"
#include "server/client_frames.h"
#include "server/display_gpu_allocators.h"
#include "server/effects.h"
#include "server/late.h"
#include "server/lock_controller.h"
#include "server/output_topology.h"
#include "server/permissions.h"
#include "server/screenshot.h"
#include "server/session_runtime.h"
#include "server/shortcuts_inhibitors.h"
#include "view/registry.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace_inventory.h"

#include <array>
#include <chrono>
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
  struct ConfigEffects;

  // Longest a resizing reflow holds for its clients' redraw before it moves on without them.
  inline constexpr double kRedrawWaitMs = 150.0;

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
  class ShellMaterial;
  class SyncobjAcquireBarrier;
  class SyncobjBufferlessCommit;
  class SyncobjSupersededRelease;
  class SyncobjUnmapRelease;
  class HintRect;
  class Keyboard;
  class KeyboardLeds;
  class LayerSurface;
  class Output;
  class Overview;
  class Seat;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct DisplacedWorkspace;
  struct OutputIdentity;
  struct WorkspaceLaunchAnchor;
  class ScratchpadManager;
  class WorkspaceDisplacement;
  class Overlays;
  class Screenshots;
  class ScreenshotSelection;
  class PointerDevices;
  class Activation;
  class Keyboards;
  class Switches;
  class TabletDevices;
  class TouchDevices;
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
    // Hides the session and starts handing the display over, when a login manager takes it back.
    void beginExitHandoff();
    // The Wayland display name, empty until the socket exists.
    const std::string& socketName() const { return m_socketName; }
    SessionState& sessionState() { return m_sessionState; }
    const SessionState& sessionState() const { return m_sessionState; }
    StateEvents& stateEvents() { return m_stateEvents; }
    SeatFocus& seatFocus() { return m_seatFocus; }
    const SeatFocus& seatFocus() const { return m_seatFocus; }

    wl_display* display() const { return m_display; }
    wlr_compositor* compositor() const { return m_compositor; }
    // Null when general.xwayland is off or the Xwayland server could not be created.
    Xwayland* xwayland() const { return m_xwayland.get(); }
    EisInput* eisInput() const { return m_eisInput.get(); }
    InputCapture* inputCapture() const { return m_inputCapture.get(); }
    GlobalShortcuts* globalShortcuts() const { return m_globalShortcuts.get(); }
    bool physicalInputDevice(const wlr_input_device* device) const;
    wlr_backend* backend() const { return m_backend; }
    wlr_session* session() const { return m_session; }
    wlr_renderer* renderer() const { return m_renderer; }
    wlr_allocator* allocator() const { return m_allocator; }
    // Allocator for every output of a secondary GPU's backend, freed with that backend.
    // See createDisplayGpuAllocator for how it routes allocations.
    wlr_allocator* displayGpuAllocator(wlr_backend* outputBackend);
    wlr_scene* scene() const { return m_scene; }
    ContentType surfaceContentType(wlr_surface* surface) const;
    // The security-context metadata for a restricted client, or null for a
    // client on the ordinary socket.
    const wlr_security_context_v1_state* clientSecurityContext(const wl_client* client) const;
    wlr_tearing_control_manager_v1* tearingControlManager() const { return m_tearingControlManager; }
    // True when any surface in the tree, subsurfaces included, carries the async tearing-control hint.
    bool surfaceTreeTearingAsync(wlr_surface* surface) const;
    ColorManager* colorManager() const { return m_colorManager.get(); }
    BackgroundEffectManager* backgroundEffect() const { return m_backgroundEffect.get(); }
    ShellMaterial& shellMaterial() const { return *m_shellMaterial; }
    const ColorDescription* surfaceImageDescription(wlr_surface* surface) const;
    const ColorDescription* surfaceTreeHdrDescription(wlr_surface* surface) const;
    void updateColorPreferences();
    SceneRoots& sceneRoots() const { return *m_sceneRoots; }
    wlr_scene_rect* backdrop() const { return m_backdrop; }
    SessionHandoff& handoff() { return m_handoff; }
    ScratchpadManager* scratchpadManager() { return m_scratchpadManager.alive() ? &*m_scratchpadManager : nullptr; }
    const ScratchpadManager* scratchpadManager() const {
      return m_scratchpadManager.alive() ? &*m_scratchpadManager : nullptr;
    }
    Overview* overview() { return m_overview.alive() ? &*m_overview : nullptr; }
    const Overview* overview() const { return m_overview.alive() ? &*m_overview : nullptr; }
    Overlays& overlays() const { return *m_overlays; }
    Permissions& permissions() const { return *m_permissions; }
    Activation& activation() const { return *m_activation; }
    Keyboards& keyboards() const { return *m_keyboards; }
    TabletDevices& tabletDevices() const { return *m_tabletDevices; }
    TouchDevices& touchDevices() const { return *m_touchDevices; }
    // Creates the border light root once the scene exists, or destroys it and unregisters it from the scene.
    void setEffectLightLayer(bool present);
    // Devices created for an emulated-input (EIS) client join the seat like physical ones.
    void addEmulatedKeyboard(wlr_input_device* device);
    // Advertise keyboard and touch to clients when such devices exist.
    void updateSeatCapabilities();
    void addEmulatedPointer(wlr_input_device* device);
    wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }
    InputMethodRelay* inputMethodRelay() const { return m_inputMethodRelay.get(); }
    Seat* seat() const { return m_seat.get(); }
    bool hasPopupGrab() const;
    Cursor* cursor() const { return m_cursor.get(); }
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
#ifdef UMBRIEL_HARNESS
    void emitRendererLostForTest();
    [[nodiscard]] bool injectPlaneCursor(std::string_view spec, std::string* error);
#endif
    Ipc* ipc() const { return m_ipc.get(); }
    HintRect& insertHint() const { return *m_insertHint; }
    uint64_t uptimeMs() const;
    LockController& lock() { return m_lock; }
    const LockController& lock() const { return m_lock; }
    Bindings& bindings() { return m_bindings; }
    ShortcutsInhibitors& shortcutsInhibitors() { return m_shortcutsInhibitors; }
    const ShortcutsInhibitors& shortcutsInhibitors() const { return m_shortcutsInhibitors; }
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

    // Record that server-wide chrome became stale. Schedules a frame on every output; the first output to frame
    // flushes it (see Output::flushDirty).
    void markDirty(Dirty what);
    // Rebuilds stale server-wide chrome: what markDirty recorded plus the chrome bits an output recorded for itself.
    // Runs after the output's own layer and layout work, since the chrome sits over the result.
    void flushChrome(Dirty fromOutput);
    Screenshots& screenshots() const { return *m_screenshots; }
    // The modal choice of an area, output or color, which input is handed to while it is up.
    ScreenshotSelection& screenshotSelection() const { return *m_screenshotSelection; }
    ApplicationLauncher& launcher() { return m_launcher; }
    void handleConfigReload(const ConfigReloadResult& result);
    [[nodiscard]] bool applyOutputPreview();
    void acceptOutputPreview(ConfigReloadResult result);
    // Re-evaluate application idle inhibitors after a surface's presentation
    // visibility changes.
    void updateIdleInhibit();
    FocusManager& focus() { return *m_focus; }
    const HitTest& hitTest() const { return *m_hitTest; }
    LayerSurfaces& layers() { return m_layers; }
    const LayerSurfaces& layers() const { return m_layers; }
    ClientFrames& clientFrames() { return m_clientFrames; }
    CaptureSessions& captureSessions() { return m_captureSessions; }
    const CaptureSessions& captureSessions() const { return m_captureSessions; }
    WorkspaceInventory& workspaceInventory() { return m_workspaceInventory; }
    const WorkspaceInventory& workspaceInventory() const { return m_workspaceInventory; }
    WorkspaceDisplacement& workspaceDisplacement() { return *m_displacement; }
    void removeView(View* view);
    void removeLayerSurface(LayerSurface* layerSurface, wlr_output* output);
    // Offers leasable connectors only while the session can show them.
    void updateDrmLeaseState();
    // Continuations such as releases and repeats still reset the idle timer, but only a new press or motion may wake
    // outputs that were powered off through a DPMS action.
    void notifyIdleActivity();
    void notifyInputActivity();

  private:
    bool startBackend();
    void createScreenshots();
    void inputCaptureStateChanged(bool active);
    void updateBackdrop();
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
    static void onNewLayerSurface(wl_listener* listener, void* data);
    static void onNewPointerConstraint(wl_listener* listener, void* data);
    static void onNewVirtualKeyboard(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardKeymap(wl_listener* listener, void* data);
    static void onPendingVirtualKeyboardDestroy(wl_listener* listener, void* data);
    static void onNewVirtualPointer(wl_listener* listener, void* data);
    static void onNewIdleInhibitor(wl_listener* listener, void* data);
    static void onIdleInhibitorDestroy(wl_listener* listener, void* data);
    static void onWorkspaceCommit(wl_listener* listener, void* data);
    static void onSetGamma(wl_listener* listener, void* data);
    static void onRendererLost(wl_listener* listener, void* data);
    static void onRendererRecoveryIdle(void* data);
    static int onStartupRulesTimer(void* data);
    static int onTerminateSignal(int signal, void* data);
    static void onKeyboardFocusChange(wl_listener* listener, void* data);

    struct PendingVirtualKeyboard {
      Server* server = nullptr;
      wlr_keyboard* keyboard = nullptr;
      wl_listener keymap{};
      wl_listener destroy{};
    };
    static void destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending);
    void recreateRenderer();
    bool applyConfig(const ConfigEffects& effects, bool preview = false);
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
    std::unique_ptr<ScreenshotSelection> m_screenshotSelection;
    std::unique_ptr<Screenshots> m_screenshots;
    wl_display* m_display = nullptr;
    wl_protocol_logger* m_protocolLogger = nullptr;
    std::unique_ptr<BackendManager> m_backendManager;
    std::unique_ptr<DrmLeaseManager> m_drmLeaseManager;
    wlr_backend* m_backend = nullptr;
    SessionHandoff m_handoff;
    wlr_session* m_session = nullptr;
    wl_listener m_sessionActive{};
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
    DisplayGpuAllocators m_displayGpuAllocators;
    wlr_compositor* m_compositor = nullptr;
    wlr_scene* m_scene = nullptr;
    wlr_content_type_manager_v1* m_contentTypeManager = nullptr;
    wlr_security_context_manager_v1* m_securityContextManager = nullptr;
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
    wlr_layer_shell_v1* m_layerShell = nullptr;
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
    wlr_pointer_constraints_v1* m_pointerConstraints = nullptr;
    wlr_relative_pointer_manager_v1* m_relativePointerManager = nullptr;
    wlr_pointer_gestures_v1* m_pointerGestures = nullptr;
    wlr_virtual_keyboard_manager_v1* m_virtualKeyboardManager = nullptr;
    wlr_virtual_pointer_manager_v1* m_virtualPointerManager = nullptr;
    wlr_tablet_manager_v2* m_tabletManager = nullptr;
    wlr_idle_inhibit_manager_v1* m_idleInhibitManager = nullptr;
    wlr_idle_notifier_v1* m_idleNotifier = nullptr;
    bool m_idleInhibited = false;
    std::unique_ptr<Activation> m_activation;
    wlr_gamma_control_manager_v1* m_gammaManager = nullptr;
    std::unique_ptr<SceneRoots> m_sceneRoots;
    wlr_scene_rect* m_backdrop = nullptr;
    LockController m_lock{*this};
    Bindings m_bindings{*this};
    ShortcutsInhibitors m_shortcutsInhibitors{*this};
    std::chrono::steady_clock::time_point m_startTime;

    std::unique_ptr<Seat> m_seat;
    std::unique_ptr<InputMethodRelay> m_inputMethodRelay;
    std::unique_ptr<Cursor> m_cursor;
    std::unique_ptr<Gestures> m_gestures;
    Late<Overview> m_overview;
    Late<ScratchpadManager> m_scratchpadManager;
    std::unique_ptr<WorkspaceDisplacement> m_displacement;
    std::unique_ptr<HintRect> m_insertHint;
    std::unique_ptr<ConfigWatcher> m_configWatcher;
    std::unique_ptr<Ipc> m_ipc;
    std::unique_ptr<Overlays> m_overlays;
    std::unique_ptr<Permissions> m_permissions;

    bool m_nested = false;
    SessionRuntime m_runtime{*this};
    ApplicationLauncher m_launcher{*this};
    std::string m_socketName;

    std::unique_ptr<Xwayland> m_xwayland;
    std::unique_ptr<EisInput> m_eisInput;
    std::unique_ptr<InputCapture> m_inputCapture;
    std::unique_ptr<GlobalShortcuts> m_globalShortcuts;
    uint32_t m_inputCaptureCapabilities = 0;
    // One-shot refresh when dynamic startup rules expire.
    wl_event_source* m_startupRulesTimer = nullptr;
    // Coalesces renderer-loss notifications until their signal dispatch and
    // active render calls have unwound.
    wl_event_source* m_rendererRecoveryIdle = nullptr;
    // SIGINT / SIGTERM, delivered on the event loop rather than in a signal
    // handler, so shutdown runs ordinary code instead of async-signal-safe code.
    wl_event_source* m_signalSources[2]{};

    wl_listener m_clientCreated{};
    wl_listener m_newOutput{};
    wl_listener m_newInput{};
    wl_listener m_newXdgToplevel{};
    wl_listener m_setXdgToplevelIcon{};
    wl_listener m_setXdgToplevelTag{};
    wl_listener m_newXdgDialog{};
    wl_listener m_newXdgPopup{};
    wl_listener m_newXdgDecoration{};
    wl_listener m_newLegacyDecoration{};
    wl_listener m_newLayerSurface{};
    wl_listener m_newPointerConstraint{};
    wl_listener m_newVirtualKeyboard{};
    wl_listener m_newVirtualPointer{};
    wl_listener m_newIdleInhibitor{};
    wl_listener m_workspaceCommit{};
    wl_listener m_setGamma{};
    wl_listener m_rendererLost{};
    // Keyboard focus drives the IPC layer listing and which window may hold a pointer constraint.
    wl_listener m_keyboardFocusChange{};

    std::unique_ptr<Keyboards> m_keyboards;
    std::unique_ptr<PointerDevices> m_pointers;
    std::unique_ptr<TouchDevices> m_touchDevices;
    std::unique_ptr<TabletDevices> m_tabletDevices;
    std::unique_ptr<Switches> m_switches;
    Dirty m_dirty = Dirty::None;
    ViewRegistry m_registry;
    Late<FocusManager> m_focus;
    Late<HitTest> m_hitTest;
    LayerSurfaces m_layers;
  };

} // namespace umbriel
