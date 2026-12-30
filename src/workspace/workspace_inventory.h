#pragma once

#include "config/workspaces.h"
#include "core/output_identity.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class Workspace;
  class WorkspaceGroup;

  // The workspace the pointer output shows and the one before it. Selection history, not keyboard focus.
  class WorkspaceHistory {
  public:
    Workspace* last() const { return m_entry.last; }
    bool browsing() const { return m_browseStart.has_value(); }
    void record(Workspace* workspace);
    void beginBrowse() { m_browseStart = m_entry; }
    void endBrowse();
    void forget(const Workspace* workspace);

  private:
    struct Entry {
      Workspace* current = nullptr;
      Workspace* last = nullptr;
    };
    Entry m_entry;
    std::optional<Entry> m_browseStart;
  };

  // Session-wide workspace policy: identifiers, global name claims, declared and runtime named workspaces, the
  // workspaces parked while no output can host them, and selection history. Each WorkspaceGroup owns the workspaces
  // attached to its output, with their order, capacity and pruning.
  class WorkspaceInventory {
  public:
    struct Hooks {
      // The output holding keyboard focus, if any.
      std::function<DesktopOutput*()> focusedOutput;
      std::function<std::unique_ptr<Workspace>(std::string id, ResolvedWorkspace, WorkspaceDeclaration)> createParked;
      std::function<void()> changed;
    };

    // Plan for materializing a declared or `--create` named workspace.
    struct CreatePlan {
      std::string name;
      WorkspaceDeclaration declaration;
      DesktopOutput* targetOutput = nullptr;
    };

    WorkspaceInventory(const DesktopOutputs& outputs, Hooks hooks);
    ~WorkspaceInventory();

    WorkspaceInventory(const WorkspaceInventory&) = delete;
    WorkspaceInventory& operator=(const WorkspaceInventory&) = delete;

    // The group holding an output's workspaces, from the moment the output is ready for windows until it goes away.
    // Null outside that and for a null output.
    WorkspaceGroup* groupOn(const DesktopOutput* output) const;
    // The pointer output's active workspace: the target of explicit workspace and layout actions, which intentionally
    // follow the pointer.
    Workspace* active() const;
    void addGroup(std::unique_ptr<WorkspaceGroup> group);
    void removeGroup(const DesktopOutput& output);

    // Immutable session-wide workspace identifier ("ws-1", "ws-2", ...).
    std::string nextId();
    // The output whose layout defaults a workspace inherits: its home output (live, or by configured name while
    // absent), else the output holding it. A homed workspace keeps one layout wherever it moves or is evacuated.
    OutputIdentity layoutIdentity(const std::string& homeOutput, const DesktopOutput* current) const;

    // Pure lookup of a live named workspace, attached or parked. Never mutates or creates.
    Workspace* findByName(std::string_view name) const;
    bool nameClaimed(std::string_view name) const;
    // The lowest positive number no live or declared workspace uses as its name.
    int lowestFreeNumber() const;

    [[nodiscard]] std::expected<CreatePlan, std::string>
    planCreation(std::string_view name, bool allowUndeclared, DesktopOutput* fallback) const;
    [[nodiscard]] std::expected<Workspace*, std::string> materialize(const CreatePlan& plan);

    void reconcileDeclared();
    void reconcileDynamic();

    const std::vector<std::unique_ptr<Workspace>>& parked() const { return m_parked; }
    void park(std::unique_ptr<Workspace> workspace);
    void reattachParked();
    // Destroys the parked workspaces while the scene and protocol objects they use still exist.
    void clearParked();

    bool returnHome(Workspace& workspace, std::string* error = nullptr);
    size_t returnAllHome(std::string* error = nullptr);

    Workspace* lastFocused() const { return m_history.last(); }
    void recordFocused(Workspace* workspace);
    // Records the preferred output's active workspace, which focus can reach without a workspace switch.
    void syncFocused();
    // Browsing in the overview counts as one switch, from the workspace it began on to `landed`: the workspaces passed
    // through in between leave the history.
    void beginBrowse();
    void endBrowse(Workspace* landed);
    // Called by a workspace being destroyed.
    void forget(const Workspace* workspace) { m_history.forget(workspace); }

  private:
    // `preferred` when it is enabled and has room, else the first enabled output with room.
    DesktopOutput* outputWithRoom(DesktopOutput* preferred) const;
    // Moves a parked workspace into `group`. Returns nullptr and leaves it parked and unchanged when the group cannot
    // take it. `home` ends its displacement.
    Workspace* attachParked(Workspace& workspace, WorkspaceGroup& group, bool home);

    const DesktopOutputs& m_outputs;
    Hooks m_hooks;
    uint64_t m_nextId = 1;
    std::vector<std::unique_ptr<WorkspaceGroup>> m_groups;
    WorkspaceHistory m_history;
    std::vector<std::unique_ptr<Workspace>> m_parked;
  };

} // namespace umbriel
