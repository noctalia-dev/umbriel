#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  class LayoutSnapshot;
  class Output;
  class ScratchpadManager;
  class View;
  class ViewRegistry;
  class Workspace;
  class WorkspaceGroup;
  class WorkspaceInventory;
  struct DisplacedWorkspace;

  // Moves an output's windows and workspaces away when it leaves the desktop, and brings them home when it returns.
  // Named workspaces travel whole or park in the inventory; the windows of an anonymous one take a temporary refuge
  // workspace, and each remembers its home.
  class WorkspaceDisplacement {
  public:
    struct Hooks {
      std::function<Output*()> preferredOutput;
      // Windows changed outputs without an ordinary workspace move.
      std::function<void()> refreshSurfaceScales;
      std::function<void()> refocus;
      std::function<void()> windowsChanged;
    };

    WorkspaceDisplacement(
        wl_event_loop* loop, const std::vector<std::unique_ptr<Output>>& outputs, ViewRegistry& views,
        WorkspaceInventory& inventory, ScratchpadManager& scratchpads, Hooks hooks
    );
    ~WorkspaceDisplacement();

    WorkspaceDisplacement(const WorkspaceDisplacement&) = delete;
    WorkspaceDisplacement& operator=(const WorkspaceDisplacement&) = delete;

    void evacuate(Output& source, Output* destination);
    // Acquire a temporary destination for an absent workspace, including when a scratchpad return outlives its refuge.
    Workspace* refugeFor(
        const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, const Output* excluded = nullptr
    );
    // Deferred to idle: outputs come back one at a time, and a returning one has no workspace group until it is fully
    // added.
    void scheduleRestore();

  private:
    // The workspace an output showed when it left. Output objects do not survive physical hotplug, so it waits here
    // until the output with the same stable name returns.
    struct Selection {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
    };
    struct RestoredViewport {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      Workspace* workspace = nullptr;
      bool geometryUnchanged = false;
    };

    static void onRestoreIdle(void* data);

    void rememberSelection(const Output& source, const WorkspaceGroup& group);
    // Records the home of every window on `workspace` that has none yet, and returns the workspace's own origin.
    // `tiledOnly` protects a live workspace's layout from the refugees about to enter it.
    std::shared_ptr<const DisplacedWorkspace> rememberHomes(Workspace& workspace, const Output& output, bool tiledOnly);
    void evacuateAnonymous(Output& source, WorkspaceGroup& group, Output* destination);
    void evacuateNamed(const Output& source, WorkspaceGroup& group, Output* destination);
    // Makes the live layout of a refuge the one its windows return to.
    void refreshHomes(Workspace& workspace);

    void restore();
    // Every displaced window, grouped by home and in the order the homes must be restored.
    std::vector<View*> displacedViews() const;
    // Restores the windows sharing one home, or finds them a refuge while it is absent. Returns how many moved.
    size_t restoreHome(std::span<View* const> views, Output& fallback, std::vector<RestoredViewport>& viewports);
    // Re-homes windows that mapped while no output existed and so never had a workspace.
    size_t attachOrphans(const Output& fallback);
    bool restoreSelections();

    wl_event_loop* m_loop;
    const std::vector<std::unique_ptr<Output>>& m_outputs;
    ViewRegistry& m_views;
    WorkspaceInventory& m_inventory;
    ScratchpadManager& m_scratchpads;
    Hooks m_hooks;
    std::vector<Selection> m_selections;
    wl_event_source* m_restoreIdle = nullptr;
  };

} // namespace umbriel
