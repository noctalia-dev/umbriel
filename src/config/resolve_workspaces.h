#pragma once

#include "config/config.h"
#include "core/output_identity.h"

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace umbriel {

  // Validation uses the same inventory rules as runtime resolution.
  bool workspaceRuleTargetExists(const Config& config, const WorkspaceConfig& rule);
  // Privacy is additive: any matching workspace rule can require protection.
  bool resolveWorkspaceCaptureBlocked(
      const Config& config, std::optional<std::string_view> name, size_t index, const OutputIdentity* output = nullptr
  );

  // Return the sole fixed-output inventory containing this zero-based workspace
  // position. Null means no fixed owner or an ambiguous owner.
  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, size_t index);
  // Return the sole fixed-output inventory containing this exact workspace
  // name. Null means no fixed owner or an ambiguous owner.
  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, std::string_view name);

  // Merged, globally unique named workspace declarations in canonical order.
  std::vector<DeclaredWorkspace> resolveDeclaredWorkspaces(const Config& config);
  std::optional<DeclaredWorkspace> findDeclaredWorkspace(const Config& config, std::string_view name);
  ResolvedWorkspaceSet resolveWorkspacesForOutput(const Config& config, const OutputIdentity& identity);
  // Workspace count a dynamic output never shrinks below.
  size_t resolveDynamicWorkspaceMinimum(const Config& config, const OutputIdentity& identity);

} // namespace umbriel
