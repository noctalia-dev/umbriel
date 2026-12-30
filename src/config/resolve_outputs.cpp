#include "config/resolve_outputs.h"

namespace umbriel {

  const OutputRule* findOutputRule(const Config& config, const OutputIdentity& identity) {
    const OutputRule* connectorRule = nullptr;
    for (const OutputRule& rule : config.outputs) {
      switch (outputNameMatch(identity, rule.name)) {
      case OutputNameMatch::Descriptor:
        return &rule;
      case OutputNameMatch::Connector:
        connectorRule = &rule;
        break;
      case OutputNameMatch::None:
        break;
      }
    }
    return connectorRule;
  }

  WorkspaceAxis resolveWorkspaceAxis(const Config& config, const OutputIdentity& identity) {
    const OutputRule* rule = findOutputRule(config, identity);
    return rule != nullptr ? rule->workspaceAxis : WorkspaceAxis::Vertical;
  }

} // namespace umbriel
