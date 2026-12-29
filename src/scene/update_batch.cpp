#include "scene/update_batch.h"

#include "wlr.h"

namespace umbriel {

  SceneUpdateBatch::SceneUpdateBatch(wlr_scene* scene) : m_scene(scene) { umbrielfx_scene_begin_update_batch(m_scene); }

  SceneUpdateBatch::~SceneUpdateBatch() { umbrielfx_scene_end_update_batch(m_scene); }

} // namespace umbriel
