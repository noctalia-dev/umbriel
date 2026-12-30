#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class View;
  class Workspace;
  class WorkspaceDisplacement;
  class WorkspaceGroup;
  class WorkspaceInventory;
  struct DisplacedWorkspace;
  struct WorkspaceLaunchAnchor;

  // Where each scratchpad window goes when it leaves its scratchpad. By name, because outputs and workspaces come and
  // go while the window is away.
  class ScratchpadReturns {
  public:
    struct Destination {
      Workspace* workspace = nullptr;
      DesktopOutput* output = nullptr;
      bool tiled = false;
      // Set when the window was saved from a refuge whose own output is still away: it stays displaced.
      std::shared_ptr<const DisplacedWorkspace> displacedFrom;
    };

    ScratchpadReturns(const DesktopOutputs& outputs, WorkspaceInventory& inventory, WorkspaceDisplacement& displacement)
        : m_outputs(outputs), m_inventory(inventory), m_displacement(displacement) {}

    ScratchpadReturns(const ScratchpadReturns&) = delete;
    ScratchpadReturns& operator=(const ScratchpadReturns&) = delete;

    // `workspace`'s own output takes precedence over `output`.
    void remember(const View* view, DesktopOutput* output, Workspace* workspace);
    void setTiled(const View* view, bool tiled);
    // The output `view` was saved from, while it is on the desktop.
    DesktopOutput* outputOf(const View* view) const;
    // Resolves the way back now and forgets it. `target` overrides the saved workspace, and `fallback` stands in for an
    // output that is gone.
    Destination take(const View* view, Workspace* target, DesktopOutput* fallback);
    void forget(const View* view);

  private:
    struct Place {
      const View* view = nullptr;
      std::string output;
      std::string workspace;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
      // A refuge can share its name with a native workspace and can be pruned while its last view is in a scratchpad.
      std::weak_ptr<WorkspaceLaunchAnchor> anchor;
      std::shared_ptr<const DisplacedWorkspace> displaced;
      bool tiled = false;
    };

    Place& placeOf(const View* view);
    // The workspace at the home a displaced one was saved from, which `home` now holds.
    static Workspace* atHome(WorkspaceGroup& home, const DisplacedWorkspace& origin);
    // The refuge it was saved from while that still stands, else a new one.
    Workspace* refuge(const Place& place, DesktopOutput* preferred) const;
    Workspace* savedOn(WorkspaceGroup& group, DesktopOutput& output, const Place& place);

    const DesktopOutputs& m_outputs;
    WorkspaceInventory& m_inventory;
    WorkspaceDisplacement& m_displacement;
    std::vector<Place> m_places;
  };

} // namespace umbriel
