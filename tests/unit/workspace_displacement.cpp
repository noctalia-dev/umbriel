#include "workspace/workspace_displacement.h"

#include "check.h"
#include "scene/desktop_outputs.h"
#include "server/late.h"
#include "view/registry.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace_inventory.h"

#include <cstring>
#include <wayland-server-core.h>

namespace {
  using umbriel::Late;

  UMBRIEL_TEST(queuedRestoreDiesWithItsOwner) {
    wl_event_loop* loop = wl_event_loop_create();
    umbriel::DesktopOutputs outputs;
    umbriel::ViewRegistry views;
    // Only referred to: a restore would be the first to use them.
    Late<umbriel::WorkspaceInventory> inventory;
    Late<umbriel::ScratchpadManager> scratchpads;
    Late<umbriel::WorkspaceDisplacement> displacement;
    displacement.emplace(
        loop, outputs, views, inventory.ref(), scratchpads.ref(), umbriel::WorkspaceDisplacement::Hooks{}
    );
    displacement->scheduleRestore();
    displacement.reset();
    // A callback that survived would run on null collaborators and crash.
    std::memset(static_cast<void*>(&displacement.ref()), 0, sizeof(umbriel::WorkspaceDisplacement));
    wl_event_loop_dispatch_idle(loop);
    wl_event_loop_destroy(loop);
  }
} // namespace

int main() { return RUN_TESTS(); }
