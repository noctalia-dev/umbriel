#ifndef TYPES_SCENE_WORKSPACE_RENDER_H
#define TYPES_SCENE_WORKSPACE_RENDER_H

#include "types/scene/render.h"

// Shared content renders into both workspace captures, but only the first may emit sampling events and advance
// feedback, so each happens once per output composition.
bool workspace_repeated(struct wlr_scene_node* node, const struct render_data* data);
// Whether the node belongs to an isolation group other than `group`; never without a group.
bool excluded_from_backdrop(struct wlr_scene_node* node, const void* group);
// Draws the entries. With a workspace pair in the options, each capture renders the complete scene with the other
// workspace filtered out, so shared strata keep their native stacking, and the pair's program composites them.
// Capture never moves or enables scene nodes.
void render_workspace_scene(const struct wlr_scene_output_state_options* options, const struct render_data* data);

#endif
