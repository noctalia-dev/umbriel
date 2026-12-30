#pragma once

#include <array>
#include <optional>
#include <string>

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class ScratchpadManager;
  class View;
  class Workspace;
  class WorkspaceGroup;
  class WorkspaceInventory;
  struct ResolvedWindowRule;
  struct ViewPointerHooks;
  struct ViewServices;
  struct WindowRuleState;

  // The configure a window draws its first buffer for: the size and state its rules, its layout and its own requests
  // give it before it maps, so that it does not open at one size and jump to another.
  class OpeningConfigure {
  public:
    OpeningConfigure(View& view, const ViewServices& services);

    OpeningConfigure(const OpeningConfigure&) = delete;
    OpeningConfigure& operator=(const OpeningConfigure&) = delete;

    // `reconfigure` replaces an earlier opening configure, after a request the client made before mapping.
    void send(bool reconfigure);
    // The rule dimensions the configure carried; zero leaves that axis to the client.
    std::array<int, 2> takeFloatingSize();
    void windowUnmapped() { m_floatingSize = {}; }

  private:
    // Where the window is about to open.
    struct Destination {
      // Null while no output has a workspace for it.
      Workspace* workspace = nullptr;
      DesktopOutput* output = nullptr;
      bool scratchpad = false;
      bool tiled = false;
    };
    struct States {
      bool fullscreen = false;
      bool windowedFullscreen = false;
      bool maximized = false;
      bool maximizedToEdges = false;
    };

    Destination resolveDestination(const ResolvedWindowRule& rule) const;
    // Lays the alone rules over `rule` when the window will be alone. True when it will.
    bool applyAloneRules(ResolvedWindowRule& rule, const Destination& destination);
    States
    resolveStates(const ResolvedWindowRule& rule, const Destination& destination, const WindowRuleState& state) const;
    void configureFullscreen(const Destination& destination, bool reconfigure);
    void configureTiled(const ResolvedWindowRule& rule, const Destination& destination, const States& states);
    void configureFloating(const ResolvedWindowRule& rule, const Destination& destination, const States& states);

    View& m_view;
    const DesktopOutputs& m_outputs;
    WorkspaceInventory& m_workspaces;
    ScratchpadManager& m_scratchpads;
    const ViewPointerHooks& m_pointer;

    std::array<int, 2> m_floatingSize{};
  };

} // namespace umbriel
