#pragma once

#include "config/workspaces.h"
#include "core/animatable.h"
#include "workspace/workspace_handle.h"
#include "workspace/workspace_slide.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class DesktopOutput;
  class Workspace;
  class WorkspaceProtocol;
  enum class WorkspaceTransfer : uint8_t;
  struct DisplacedWorkspace;
  struct WorkspaceContext;

  class WorkspaceGroup : public Animatable {
  public:
    WorkspaceGroup(const WorkspaceContext& context, const WorkspaceProtocol& protocol, DesktopOutput& output);
    ~WorkspaceGroup() override;

    WorkspaceGroup(const WorkspaceGroup&) = delete;
    WorkspaceGroup& operator=(const WorkspaceGroup&) = delete;

    DesktopOutput* output() const { return m_output; }
    const WorkspaceGroupHandle& handle() const { return m_handle; }
    Workspace* active() const { return m_active; }
    Workspace* previous() const { return m_previous; }
    bool dynamic() const { return m_dynamic; }
    bool hasCapacity() const { return storedWorkspaceCount() < kMaxWorkspaces; }
    Workspace* workspaceAt(size_t index) const;
    Workspace* workspaceAtClamped(size_t index) const;
    // Match an explicit name only, preferring native workspaces over temporary refugees. Multiple refugees with the
    // same name are ambiguous and return null. Anonymous numeric labels are positions.
    Workspace* workspaceNamed(std::string_view name) const;
    // The workspace to use here that is not somebody's refuge: the active one, else the first.
    Workspace* nativeWorkspace() const;
    // Whether `workspace` is one of this output's workspaces now, not merely reserved for a launch.
    bool lists(const Workspace& workspace) const;
    size_t workspaceCount() const { return m_workspaces.size(); }
    // Direction this output arranges its workspaces along, cached from configuration
    // so rendering and input never re-resolve it per event.
    WorkspaceAxis workspaceAxis() const { return m_workspaceAxis; }

    void activate(Workspace* workspace, bool animate = true);
    void select(Workspace* workspace);
    void deactivate(Workspace* workspace);
    // Ending a browse makes `previous` the workspace it began on, or leaves it as it was when that one is active again.
    void beginBrowse();
    void endBrowse();
    // Dynamic groups reuse their highest empty anonymous workspace before appending. Static groups reject protocol
    // create requests because their configured inventory is exact.
    Workspace* createWorkspace(const char* name);
    // Moves the workspace object to `destination` at its canonical sorted position, retaining identity, layout, and
    // views. WorkspaceInventory::transfer is the way in.
    bool transferTo(Workspace& source, WorkspaceGroup& destination, WorkspaceTransfer transfer, std::string* error);
    // Drop one ordinary (non-sentinel, non-active) empty anonymous workspace when at capacity so a pending named
    // workspace can attach without consuming either edge sentinel.
    bool reclaimEmptyAnonymousForCapacity();
    // Adopt an existing (parked) workspace into this group at its canonical sorted position.
    // Requires canAdopt(), so a workspace is never dropped by a refused adoption.
    Workspace* adoptWorkspace(std::unique_ptr<Workspace> workspace);
    bool canAdopt() const { return m_output != nullptr && hasCapacity(); }
    // Detach a workspace from this group without destroying it (e.g. hotplug evacuation when no fallback fits).
    std::unique_ptr<Workspace> detachWorkspace(Workspace& workspace);
    // Materialize a new named workspace directly on this group at its canonical sorted position.
    Workspace* createNamedWorkspace(std::string name, WorkspaceDeclaration declaration, std::string* error = nullptr);
    // Acquire a temporary workspace for one absent home, including on a fixed output. Explicit names survive, while
    // anonymous workspaces use their new numeric position. Original identities keep matching names separate.
    Workspace* displacedDestination(std::shared_ptr<const DisplacedWorkspace> origin);
    // Recreate runtime inventory at its saved position when the output receiving a transfer returns.
    Workspace* restoreTransferredWorkspace(const DisplacedWorkspace& origin);
    Workspace* insertDynamicWorkspace(size_t index);
    bool moveActiveWorkspace(int direction);
    void reconcileInventory();
    void refreshLayouts();
    // Re-resolve the output's workspace axis, settling any live slide on the old
    // axis first. Called before per-workspace layout resolution.
    void refreshWorkspaceAxis();
    void reconcileDynamic(Workspace* protect = nullptr);
    // A retained launch destination rejoins the visible inventory when its first toplevel claims it.
    void restoreLaunchWorkspace(Workspace& workspace);
    void invalidateLaunchReservations();
    // Every workspace, not just the active one: a client can change fullscreen state while another workspace is
    // showing, and that workspace still owes it a configure at the right size.
    void flushArrange();

    WorkspaceSlide& slide() { return m_slide; }
    const WorkspaceSlide& slide() const { return m_slide; }
    // Makes `workspace` the active one, and the one it replaces the previous. activate() is the whole switch; its slide
    // commits to the workspace it lands on through this.
    void replaceActive(Workspace& workspace);
    // Advances the workspace slide; returns true while it is still running.
    AnimationPhase animationPhase() const override { return AnimationPhase::Workspaces; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const DesktopOutput* output) const override { return m_output == output; }

  private:
    std::unique_ptr<Workspace>
    createConfiguredWorkspace(ResolvedWorkspace workspace, size_t index, WorkspaceDeclaration declaration = {});
    // Out of the inventory; destroyed unless the caller keeps it.
    std::unique_ptr<Workspace> take(size_t index);
    // Tells the overview that workspaces came, went or changed places.
    void inventoryChanged();
    // Shows a workspace that just joined. An empty fallback it replaces is not remembered as the previous one.
    void showArrival(Workspace& workspace);
    // Shows the first workspace when none is active.
    void ensureActive();
    std::unique_ptr<Workspace> createFromOrigin(const DisplacedWorkspace& origin, size_t index);
    Workspace* insert(size_t index, std::unique_ptr<Workspace> workspace);
    // The live position, unlike the workspace's cached index; the workspace count when it is not listed.
    size_t positionOf(const Workspace& workspace) const;
    Workspace* insertAnonymous(size_t index);
    // The workspace an output takes when it has none of its own: the lowest free global number on a "global" output,
    // else an anonymous one.
    Workspace* appendFallbackWorkspace();
    // True while the active workspace is the empty fallback of a global output, which an arriving workspace replaces.
    bool replacesFallback() const;
    // On a global output, give an anonymous workspace the lowest free global number before it joins the inventory.
    void claimGlobalName(Workspace& workspace);
    void refreshWorkspaceMetadata();
    bool pruneDisplacedWorkspaces();
    bool pruneEphemeralWorkspaces(Workspace* protect = nullptr);
    size_t storedWorkspaceCount() const { return m_workspaces.size() + m_reservedWorkspaces.size(); }
    // The scratchpad workspaces presented on this output. They are in no inventory, so the passes over it add these.
    std::vector<Workspace*> scratchpadWorkspaces() const;

    const WorkspaceContext& m_context;
    DesktopOutput* m_output = nullptr;
    WorkspaceGroupHandle m_handle;
    Workspace* m_active = nullptr;
    Workspace* m_previous = nullptr;
    // Ids, because browsing can prune either workspace.
    struct BrowseStart {
      std::string active;
      std::string previous;
    };
    BrowseStart m_browseStart;
    bool m_dynamic = false;
    bool m_global = false;
    WorkspaceAxis m_workspaceAxis = WorkspaceAxis::Vertical;
    std::vector<std::unique_ptr<Workspace>> m_workspaces;
    std::vector<std::unique_ptr<Workspace>> m_reservedWorkspaces;
    WorkspaceSlide m_slide{*this, m_context};
  };

} // namespace umbriel
