#pragma once

namespace umbriel {

  class LayerSurfaces;
  class Overview;
  class ScratchpadManager;
  class ViewRegistry;
  class WorkspaceInventory;

  // The owners of everything on the desktop, for work that spans them: choosing focus, running actions, taking
  // snapshots.
  struct Desktop {
    ViewRegistry& views;
    LayerSurfaces& layers;
    WorkspaceInventory& workspaces;
    ScratchpadManager& scratchpads;
    Overview& overview;
  };

} // namespace umbriel
