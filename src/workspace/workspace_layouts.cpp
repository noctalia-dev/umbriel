#include "workspace/workspace_layouts.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "config/store.h"
#include "scene/desktop_output.h"
#include "workspace/displaced_workspace.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

namespace umbriel {

  bool displacedLayoutCurrent(const DisplacedWorkspace& origin) {
    return origin.transferredLayout ? origin.configGeneration >= configStore().workspaceLayoutGeneration()
                                    : origin.configGeneration == configStore().generation();
  }

  ResolvedLayoutConfig displacedWorkspaceLayout(const DisplacedWorkspace& origin) {
    if (origin.transferredLayout && displacedLayoutCurrent(origin)) {
      return *origin.transferredLayout;
    }
    ResolvedLayoutConfig layout = origin.workspaceNamed
        ? resolveWorkspaceLayout(config(), origin.identity(), origin.workspaceName, origin.workspaceIndex)
        : resolveUnnamedWorkspaceLayout(config(), origin.identity(), origin.workspaceIndex);
    if (displacedLayoutCurrent(origin) && origin.layoutModeOverride) {
      layout.mode = *origin.layoutModeOverride;
    }
    return layout;
  }

  ResolvedLayoutConfig configuredWorkspaceLayout(
      const WorkspaceInventory& inventory, const Workspace& workspace, size_t index, TransferredLayout transferred
  ) {
    if (transferred == TransferredLayout::Keep && workspace.transferred()) {
      return workspace.layoutConfig();
    }
    if (const auto& origin = workspace.displacedWorkspace()) {
      return displacedWorkspaceLayout(*origin);
    }
    const DesktopOutput* output = workspace.group()->output();
    if (workspace.named()) {
      const OutputIdentity identity = inventory.layoutIdentity(workspace.homeOutput(), output);
      return resolveWorkspaceLayout(config(), identity, workspace.name(), index);
    }
    return resolveUnnamedWorkspaceLayout(config(), output->identity(), index);
  }

} // namespace umbriel
