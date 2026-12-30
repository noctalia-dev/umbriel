#include "input/cursor.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "server/ipc.h"
#include "server/output_region_capture_protocol.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"

#include <memory>

namespace umbriel {

  int Server::onStartupRulesTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    for (const auto& view : self->m_registry.all()) {
      view->ruleEffects().refreshStartup();
    }
    for (const auto& layer : self->m_layers->all()) {
      layer->refreshStartupRuleEffects();
    }
    return 0;
  }

  void Server::onNewInput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newInput);
    self->addInputDevice(static_cast<wlr_input_device*>(data));
  }

  void Server::onKeyboardFocusChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_keyboardFocusChange);
    self->stateEvents().changed(StateEvent::Layers);
  }

} // namespace umbriel
