#pragma once

struct wlr_scene;

namespace umbriel {

  // Visibility, output membership and damage are stale until the outermost batch ends.
  class SceneUpdateBatch {
  public:
    explicit SceneUpdateBatch(wlr_scene* scene);
    ~SceneUpdateBatch();
    SceneUpdateBatch(const SceneUpdateBatch&) = delete;
    SceneUpdateBatch& operator=(const SceneUpdateBatch&) = delete;

  private:
    wlr_scene* m_scene;
  };

} // namespace umbriel
