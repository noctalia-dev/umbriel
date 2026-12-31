#pragma once

#include "scene/scene_context.h"

namespace umbriel {

  class AppIcons;
  class BackgroundEffectManager;
  class SurfaceColors;

  // What clients declared about their surfaces beyond the buffers, which a copy of one has to carry too.
  struct SurfaceTraits {
    const SurfaceColors& colors;
    BackgroundEffectManager& backgroundEffects;
  };

  // What a live preview of a window is drawn from.
  struct PreviewContext {
    SceneContext scene;
    SurfaceTraits surfaces;
    AppIcons& icons;
  };

} // namespace umbriel
