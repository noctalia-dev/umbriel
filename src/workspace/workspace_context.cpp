#include "workspace/workspace_context.h"

#include "core/session_state.h"
#include "overview/overview.h"

namespace umbriel {

  bool WorkspaceContext::overviewActive() const { return !session.state.dismantling() && desktop.overview.active(); }

} // namespace umbriel
