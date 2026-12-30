#include "workspace/displaced_home.h"

#include "workspace/displaced_workspace.h"

#include <memory>
#include <utility>

namespace umbriel {

  DisplacedHome DisplacedHome::at(std::shared_ptr<const DisplacedWorkspace> origin) {
    DisplacedHome home;
    home.outputName = origin->outputName;
    home.workspaceName = origin->workspaceName;
    home.workspaceIndex = origin->workspaceIndex;
    home.workspaceNamed = origin->workspaceNamed;
    home.layoutModeOverride = origin->layoutModeOverride;
    home.configGeneration = origin->configGeneration;
    home.workspaceOrigin = std::move(origin);
    return home;
  }

} // namespace umbriel
