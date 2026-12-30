#pragma once

#include <cstdint>

struct wl_listener;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  class DesktopOutputs;
  class Workspace;
  class WorkspaceGroup;
  class WorkspaceInventory;
  struct ResolvedWindowRule;

  // Helpers shared by the View implementation files.
  namespace view_detail {
    // Direct child of the xdg scene tree that holds the toplevel subsurface tree.
    wlr_scene_node* toplevelSurfaceTreeNode(wlr_scene_tree* xdgTree, wlr_surface* mainSurface);
    // What to do about a named workspace the rule selects while it is not on any output.
    enum class RuleWorkspace : uint8_t { Create, Predict };
    // The group the placement rules open a window in.
    WorkspaceGroup* windowRuleWorkspaceGroup(
        WorkspaceInventory& inventory, const DesktopOutputs& outputs, const ResolvedWindowRule& rule,
        WorkspaceGroup* fallback, RuleWorkspace missing = RuleWorkspace::Create
    );
    Workspace*
    windowRuleWorkspace(const WorkspaceInventory& inventory, WorkspaceGroup* group, const ResolvedWindowRule& rule);
  } // namespace view_detail

} // namespace umbriel
