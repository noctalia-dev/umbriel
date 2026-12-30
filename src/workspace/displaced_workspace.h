#pragma once

#include "config/config.h"
#include "config/resolve_workspaces.h"
#include "core/output_identity.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace umbriel {

  // Own the monitor identity while its DesktopOutput is absent. Temporary refuge workspaces retain explicit names,
  // while anonymous ones use their current numeric position. Layout rules and returning windows retain the original
  // home.
  struct DisplacedWorkspace {
    std::string outputName;
    std::string outputMake;
    std::string outputModel;
    std::string outputSerial;
    std::string workspaceName;
    size_t workspaceIndex = 0;
    bool workspaceNamed = false;
    uint64_t configGeneration = 0;
    std::optional<LayoutMode> layoutModeOverride;
    // Runtime inventory and layout survive output loss until relevant configuration changes.
    std::optional<ResolvedLayoutConfig> transferredLayout;

    OutputIdentity identity() const {
      return {
          .connector = outputName,
          .make = outputMake,
          .model = outputModel,
          .serial = outputSerial,
      };
    }

    // Whether the home this was saved from is private under the current rules.
    bool captureBlocked(const Config& config) const {
      const OutputIdentity output = identity();
      return resolveWorkspaceCaptureBlocked(
          config, workspaceNamed ? std::optional<std::string_view>{workspaceName} : std::nullopt, workspaceIndex,
          &output
      );
    }
  };

} // namespace umbriel
