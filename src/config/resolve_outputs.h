#pragma once

#include "config/config.h"
#include "core/output_identity.h"

namespace umbriel {

  // Descriptor-specific output sections override connector fallbacks.
  const OutputRule* findOutputRule(const Config& config, const OutputIdentity& identity);
  // Direction the output arranges its workspaces along; vertical when no rule matches.
  WorkspaceAxis resolveWorkspaceAxis(const Config& config, const OutputIdentity& identity);

} // namespace umbriel
