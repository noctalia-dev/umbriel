#include "workspace/scratchpad_backdrop.h"

#include "config/config.h"
#include "config/store.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/scene_roots.h"
#include "scene/update_batch.h"
#include "wlr.h"

#include <algorithm>

namespace umbriel {

  ScratchpadBackdrop::ScratchpadBackdrop(SceneContext scene)
      : m_scene(scene), m_root(scene.roots.tree(SceneRoot::Scratchpads)) {}

  ScratchpadBackdrop::~ScratchpadBackdrop() {
    while (!m_nodes.empty()) {
      release(*m_nodes.begin()->first);
    }
  }

  void ScratchpadBackdrop::release(const DesktopOutput& output) {
    const auto nodes = m_nodes.find(&output);
    if (nodes == m_nodes.end()) {
      return;
    }
    wlr_scene_node_destroy(&nodes->second.dim->node);
    wlr_scene_node_destroy(&nodes->second.blur->node);
    m_nodes.erase(nodes);
  }

  ScratchpadBackdrop::Nodes& ScratchpadBackdrop::nodesOn(const DesktopOutput& output) {
    const auto [nodes, created] = m_nodes.try_emplace(&output);
    if (created) {
      static constexpr float kBlack[4] = {0.0F, 0.0F, 0.0F, 1.0F};
      nodes->second = {.dim = wlr_scene_rect_create(m_root, 1, 1, kBlack), .blur = wlr_scene_blur_create(m_root, 1, 1)};
      for (wlr_scene_node* node : {&nodes->second.dim->node, &nodes->second.blur->node}) {
        wlr_scene_node_lower_to_bottom(node);
        wlr_scene_node_set_enabled(node, false);
      }
    }
    return nodes->second;
  }

  void ScratchpadBackdrop::bindEffect(const DesktopOutput& output, const AnimatedValue& fade) {
    if (const auto nodes = m_nodes.find(&output); nodes != m_nodes.end()) {
      m_scene.effects.bindAnimation(&nodes->second.dim->node, AnimationEvent::Scratchpad, fade);
      m_scene.effects.bindAnimation(&nodes->second.blur->node, AnimationEvent::Scratchpad, fade);
    }
  }

  void ScratchpadBackdrop::update(const DesktopOutput& output, float alpha) {
    const auto& pad = config().animation.scratchpad;
    const bool dimmed = pad.dim > 0.0 && alpha > 0.001F;
    const bool blurred = pad.blur && config().appearance.blur.enabled && alpha > 0.001F;
    wlr_box box{};
    wlr_output_layout_get_box(m_scene.outputs.layout(), output.wlr(), &box);

    const SceneUpdateBatch batch(m_root->node);
    const auto [dim, blur] = nodesOn(output);
    wlr_scene_node_set_enabled(&dim->node, dimmed);
    if (dimmed) {
      wlr_scene_node_set_position(&dim->node, box.x, box.y);
      wlr_scene_rect_set_size(dim, box.width, box.height);
      const float color[4] = {0.0F, 0.0F, 0.0F, std::clamp(static_cast<float>(pad.dim * alpha), 0.0F, 1.0F)};
      wlr_scene_rect_set_color(dim, color);
    }
    wlr_scene_node_set_enabled(&blur->node, blurred);
    if (blurred) {
      wlr_scene_node_set_position(&blur->node, box.x, box.y);
      wlr_scene_blur_set_size(blur, box.width, box.height);
      wlr_scene_blur_set_corner_radius(blur, 0);
      wlr_scene_blur_set_alpha(blur, alpha);
      // The fade moves alpha alone; strength stays independent of it.
      wlr_scene_blur_set_strength(blur, static_cast<float>(pad.blurStrength));
    }
  }

} // namespace umbriel
