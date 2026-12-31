#pragma once

#include "config/layout.h"

#include <cstddef>

namespace umbriel {

  class Workspace;
  class WorkspaceInventory;
  struct DisplacedWorkspace;

  // Whether the configuration a displaced workspace was saved under still decides its layout.
  bool displacedLayoutCurrent(const DisplacedWorkspace& origin);
  // The layout a displaced workspace keeps while away from its home.
  ResolvedLayoutConfig displacedWorkspaceLayout(const DisplacedWorkspace& origin);

  // A transferred workspace keeps the layout it moved with until a reload that touches layouts.
  enum class TransferredLayout : uint8_t { Keep, Resolve };
  // The layout configured for `workspace` at position `index` of its output.
  ResolvedLayoutConfig configuredWorkspaceLayout(
      const WorkspaceInventory& inventory, const Workspace& workspace, size_t index, TransferredLayout transferred
  );

} // namespace umbriel
