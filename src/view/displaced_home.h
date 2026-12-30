#pragma once

#include "config/layout.h"
#include "layout/layout.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace umbriel {

  struct DisplacedWorkspace;

  // The output, workspace, and layout member to restore after output loss.
  // A still-live refuge output records its native members before displaced
  // windows enter, so its own layout cannot be polluted by the evacuation.
  // The snapshot itself never owns a View pointer.
  struct DisplacedHome {
    std::string outputName;
    std::string workspaceName;
    size_t workspaceIndex = 0;
    bool workspaceNamed = false;
    std::shared_ptr<const LayoutSnapshot> layoutSnapshot;
    LayoutMemberId layoutMember = 0;
    bool ownsNamedScrollingColumnExtent = false;
    // A late owner width can settle while this window is temporarily attached
    // to another output. Replay it after restoring the captured home layout.
    std::optional<int> pendingNamedScrollingColumnExtentPx;
    std::optional<double> pendingNamedScrollingColumnExtent;
    std::optional<LayoutMode> layoutModeOverride;
    // Position relative to the full logical output. Unlike the ordinary
    // usable-area memory, this stays stable while a returning panel has not
    // recreated its exclusive zone yet.
    std::optional<std::array<double, 2>> floatingOutputPosition;
    uint64_t configGeneration = 0;
    // True while this view is still at home and only carries a clean
    // snapshot taken before foreign refugees entered its layout.
    bool layoutProtectionOnly = false;
    std::shared_ptr<const DisplacedWorkspace> workspaceOrigin;

    // A return to `origin`, with no layout slot or position of its own.
    static DisplacedHome at(std::shared_ptr<const DisplacedWorkspace> origin);
  };

} // namespace umbriel
