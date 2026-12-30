#pragma once

#include "config/config.h"
#include "core/output_identity.h"

#include <cstddef>
#include <string_view>

namespace umbriel {

  ResolvedLayoutConfig resolveGlobalLayout(const Config& config);
  // A scratchpad's layout: [layout] with `stacking` as the mode, then the pad's own `layout` keys. A name without a
  // definition, as the implicit pad has, gets only the first part.
  ResolvedLayoutConfig resolveScratchpadLayout(const Config& config, std::string_view name);
  ResolvedLayoutConfig
  resolveWorkspaceLayout(const Config& config, const OutputIdentity& identity, std::string_view name, size_t index);
  // Resolve layout for an unattached named workspace (no current output).
  ResolvedLayoutConfig resolveDetachedWorkspaceLayout(const Config& config, std::string_view name);
  // Resolve an unnamed dynamic workspace. Its numeric protocol label is not an
  // explicit name selector, so only index rules match it.
  ResolvedLayoutConfig
  resolveUnnamedWorkspaceLayout(const Config& config, const OutputIdentity& identity, size_t index);

} // namespace umbriel
