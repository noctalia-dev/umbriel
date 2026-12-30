#pragma once

struct wlr_scene;
struct wlr_scene_node;

namespace umbriel {

  // Visibility, output membership and damage are stale until the outermost batch ends.
  class SceneUpdateBatch {
  public:
    explicit SceneUpdateBatch(wlr_scene* scene);
    // The scene holding `node`.
    explicit SceneUpdateBatch(const wlr_scene_node& node);
    ~SceneUpdateBatch();
    SceneUpdateBatch(const SceneUpdateBatch&) = delete;
    SceneUpdateBatch& operator=(const SceneUpdateBatch&) = delete;

  private:
    wlr_scene* m_scene;
  };

} // namespace umbriel
