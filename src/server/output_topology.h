#pragma once

#include "config/value_parse.h"
#include "output/connector_hdr_state.h"
#include "output/enable_overrides.h"
#include "output/greeter_layout.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>

struct wlr_box;
struct wlr_output;
struct wlr_output_configuration_v1;
struct wlr_output_layout;
struct wlr_output_manager_v1;

namespace umbriel {
  class DesktopOutput;
  class Output;
  class Server;

  // Owns every output, their layout, and which of them are on the desktop, and carries out each change to that set. An
  // output leaving the desktop hands its windows over first; DPMS only cuts power and changes nothing here.
  class OutputTopology {
  public:
    explicit OutputTopology(Server& server);
    ~OutputTopology();

    OutputTopology(const OutputTopology&) = delete;
    OutputTopology& operator=(const OutputTopology&) = delete;

    void createLayout();
    void connectManager();
    // Call once the cursor is attached: wlr_cursor's own listener must clamp the pointer first.
    void watchLayout();
    void disconnect();
    void clear();

    const std::vector<std::unique_ptr<Output>>& all() const { return m_outputs; }
    // The output holding keyboard focus, or nullptr when focus is not on any
    // output (no surface, or an unmapped workspace).
    DesktopOutput* focused() const;

    void add(wlr_output* output);
    void remove(Output* output);
    // Change logical desktop membership through the same atomic transaction as
    // wlr-output-management. Unlike DPMS, this displaces and restores views.
    bool setEnabled(Output& output, bool enabled);
    bool initialEnabled(const Output& output);
    // Apply the configured state of every output. False when one of them refused it.
    bool applyConfig();
    void clearEnableOverrides() { m_enableOverrides.clear(); }
    // Tell output-management clients, IPC and input capture about the current state.
    void publish();

    // Create and destroy headless outputs at runtime, which is how a test drives a monitor being unplugged and coming
    // back. `mode` sizes the new output and paces its frames; without one it starts at 1280x720. Returns the new
    // output's name, or an empty string with `error` set.
    std::string createHeadless(const std::string& name, std::optional<OutputMode> mode, std::string* error);
    bool destroy(const std::string& name, std::string* error);

    // Power every output back on, but only when all of them are off. A named DPMS action therefore remains in effect
    // while another output is still awake.
    void wake();
    // Re-send every surface's output scale (views, layer surfaces, popups). Run after anything that changes an output's
    // scale or moves surfaces between outputs outside setWorkspace; the notifies dedup, so extra calls are cheap.
    void refreshSurfaceScales();

    const std::optional<GreeterLayout>& greeterLayout() const { return m_greeterLayout; }
    void setGreeterLayout(std::optional<GreeterLayout> layout) { m_greeterLayout = std::move(layout); }
    void finishGreeterLayout();
    ConnectorHdrState& connectorHdrState() { return m_connectorHdrState; }

  private:
    static void onApply(wl_listener* listener, void* data);
    static void onTest(wl_listener* listener, void* data);
    static void onLayoutChange(wl_listener* listener, void* data);

    bool apply(wlr_output_configuration_v1* config, bool testOnly);
    bool commitEnabled(Output& target, bool enabled);
    bool applyGreeterLayout(const GreeterLayout& layout);
    // Where windows go when `leaving` leaves the desktop.
    Output* evacuationTarget(const Output& leaving) const;

    Server& m_server;
    wlr_output_manager_v1* m_manager = nullptr;
    std::vector<std::unique_ptr<Output>> m_outputs;
    // Output-management choices are session state. Preserve them across
    // backend object recreation, without transferring a choice between
    // different identified monitors. An output-policy config reload clears
    // them.
    OutputEnableOverrides m_enableOverrides;
    ConnectorHdrState m_connectorHdrState;
    std::optional<GreeterLayout> m_greeterLayout;
    wl_event_source* m_greeterLayoutIdle = nullptr;
    // Name to give the next output the backend hands over, set while createHeadless is adding one.
    std::string m_pendingName;
    // Layout mutations emit synchronously. Hold publication until a multi-output transaction has reached its final
    // logical state.
    bool m_deferPublish = false;
    wl_listener m_apply{};
    wl_listener m_test{};
    wl_listener m_layoutChange{};
  };

} // namespace umbriel
