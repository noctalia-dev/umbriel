#pragma once

#include "scene/scene_context.h"

#include <unordered_map>

struct wlr_scene_blur;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class AnimatedValue;
  class DesktopOutput;

  // The dim and blur each output draws behind its modal scratchpad.
  class ScratchpadBackdrop {
  public:
    explicit ScratchpadBackdrop(SceneContext scene);
    ~ScratchpadBackdrop();

    ScratchpadBackdrop(const ScratchpadBackdrop&) = delete;
    ScratchpadBackdrop& operator=(const ScratchpadBackdrop&) = delete;

    // `alpha` is how far the pad the backdrop belongs to has faded in.
    void update(const DesktopOutput& output, float alpha);
    // The scratchpad effect follows the pad that owns the alpha while it animates.
    void bindEffect(const DesktopOutput& output, const AnimatedValue& fade);
    void release(const DesktopOutput& output);

  private:
    struct Nodes {
      wlr_scene_rect* dim = nullptr;
      wlr_scene_blur* blur = nullptr;
    };

    Nodes& nodesOn(const DesktopOutput& output);

    SceneContext m_scene;
    wlr_scene_tree* m_root;
    std::unordered_map<const DesktopOutput*, Nodes> m_nodes;
  };

} // namespace umbriel
