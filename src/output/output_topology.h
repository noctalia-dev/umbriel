#pragma once

#include "config/value_parse.h"
#include "core/session_context.h"
#include "focus/desktop.h"
#include "output/connector_hdr_state.h"
#include "output/enable_overrides.h"
#include "output/greeter_layout.h"
#include "output/output_preview.h"
#include "scene/scene_context.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <wayland-server-core.h>

struct wlr_backend;
struct wlr_output;
struct wlr_output_configuration_v1;
struct wlr_output_manager_v1;

namespace umbriel {
  class DesktopOutput;
  class FocusManager;
  class Output;
  class WorkspaceDisplacement;

  // Owns every output, their layout, and which of them are on the desktop, and carries out each change to that set. An
  // output leaving the desktop hands its windows over first; DPMS only cuts power and changes nothing here.
  class OutputTopology {
  public:
    // What the parts of the compositor above the outputs do at each step of a change.
    struct Hooks {
      std::function<std::unique_ptr<Output>(wlr_output*)> create;
      // The output has its first state and its layers are arranged. It gets its workspaces and effects.
      std::function<void(Output&)> started;
      // A drag, resize or swipe in progress ends before the outputs change under it.
      std::function<void()> endInteractions;
      // The backend is destroying the output. Everything that refers to it lets go while it is still valid.
      std::function<void(Output&)> leaving;
      // Its windows are elsewhere, and it goes next.
      std::function<void(Output&)> evacuated;
      // Which outputs exist, or which of them are on the desktop, changed. A lock covers them all before a frame.
      std::function<void()> membershipChanged;
      std::function<void()> layoutChanged;
      // Clients were told the current state.
      std::function<void()> published;
      OutputPreview::Hooks preview;
    };

    OutputTopology(
        const SceneContext& scene, const SessionContext& session, const Desktop& desktop,
        WorkspaceDisplacement& displacement, FocusManager& focus, Hooks hooks
    );
    ~OutputTopology();

    OutputTopology(const OutputTopology&) = delete;
    OutputTopology& operator=(const OutputTopology&) = delete;

    void createLayout(wl_display* display);
    // Serves wlr-output-management, whose requests are committed to `backend`.
    void connect(wl_display* display, wlr_backend* backend);
    // Call once the cursor is attached: wlr_cursor's own listener must clamp the pointer first.
    void watchLayout();
    void disconnect();
    void clear();

    const std::vector<std::unique_ptr<Output>>& all() const { return m_outputs; }
    void add(wlr_output* wlr);
    void remove(Output& output);
    // Change logical desktop membership through the same atomic transaction as
    // wlr-output-management. Unlike DPMS, this displaces and restores views.
    bool setEnabled(Output& output, bool enabled);
    // DPMS. The output keeps its place and its windows.
    [[nodiscard]] bool setPowered(Output& output, bool powered);
    // Power every output back on, but only when all of them are off. A named DPMS action therefore remains in effect
    // while another output is still awake.
    void wake();
    // Apply the configured state of every output. False when one of them refused it, which leaves that output as it was
    // and the others with their new state.
    bool applyConfig();
    void clearEnableOverrides() { m_enableOverrides.clear(); }
    // Tell output-management clients, IPC and input capture about the current state.
    void publish();

    // The display change being tried out, if any. It ends when outputs come or go.
    OutputPreview& preview() { return m_preview; }

    // Create and destroy headless outputs at runtime, which is how a test drives a monitor being unplugged and coming
    // back. `mode` sizes the new output and paces its frames; without one it starts at 1280x720. Returns the new
    // output's name, or an empty string with `error` set.
    std::string createHeadless(const std::string& name, std::optional<OutputMode> mode, std::string* error);
    bool destroy(const std::string& name, std::string* error);

    // Re-send every surface's output scale (views, layer surfaces, popups). Run after anything that changes an output's
    // scale or moves surfaces between outputs outside setWorkspace; the notifies dedup, so extra calls are cheap.
    void refreshSurfaceScales();

    // The layout a login session takes over from the desktop.
    void setGreeterLayout(std::optional<GreeterLayout> layout) { m_greeterLayout = std::move(layout); }
    // Applies it once the backend has announced its outputs, and again after every reconnect.
    void placeForGreeter();
    ConnectorHdrState& connectorHdrState() { return m_connectorHdrState; }

#ifdef UMBRIEL_HARNESS
    // Makes the next backend commits of output-management requests fail halfway, as a second GPU refusing its share
    // would.
    void failCommitsForTest(unsigned count) { m_failingCommits = count; }
#endif

  private:
    static void onApply(wl_listener* listener, void* data);
    static void onTest(wl_listener* listener, void* data);
    static void onLayoutChange(wl_listener* listener, void* data);

    struct RequestedHead;

    bool apply(wlr_output_configuration_v1* config, bool testOnly);
    // Moves the outputs of a committed request on and off the desktop.
    void adopt(const std::vector<RequestedHead>& requested);
    bool commitEnabled(Output& target, bool enabled);
    bool initialEnabled(const Output& output);
    void scheduleGreeterPlacement(wl_event_loop* loop);
    bool applyGreeterLayout(const GreeterLayout& layout);
    // Hands the windows of an output that is off the desktop to another one, or parks them.
    void evacuate(Output& leaving);

    SceneContext m_scene;
    SessionContext m_session;
    Desktop m_desktop;
    WorkspaceDisplacement& m_displacement;
    FocusManager& m_focus;
    Hooks m_hooks;
    wlr_backend* m_backend = nullptr;
    wlr_output_manager_v1* m_manager = nullptr;
    std::vector<std::unique_ptr<Output>> m_outputs;
    OutputPreview m_preview;
    // Output-management choices are session state. Preserve them across
    // backend object recreation, without transferring a choice between
    // different identified monitors. An output-policy config reload clears
    // them.
    OutputEnableOverrides m_enableOverrides;
    ConnectorHdrState m_connectorHdrState;
    std::optional<GreeterLayout> m_greeterLayout;
    bool m_greeterPlaced = false; // the outputs present at startup have been placed
    wl_event_source* m_greeterPlacementIdle = nullptr;
    // Name to give the next output the backend hands over, set while createHeadless is adding one.
    std::string m_pendingName;
    // Layout mutations emit synchronously. Hold publication until a multi-output transaction has reached its final
    // logical state.
    bool m_deferPublish = false;
#ifdef UMBRIEL_HARNESS
    unsigned m_failingCommits = 0;
#endif
    wl_listener m_apply{};
    wl_listener m_test{};
    wl_listener m_layoutChange{};
  };

} // namespace umbriel
