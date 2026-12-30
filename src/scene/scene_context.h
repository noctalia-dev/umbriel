#pragma once

namespace umbriel {

  class AnimationClock;
  class CloseSnapshots;
  class DesktopOutputs;
  class EffectRegistry;
  class SceneRoots;

  // What anything drawn on the desktop works with: where it can appear, the trees it hangs under, the clock that moves
  // it, its effect programs, and the frozen copies it leaves behind when it closes.
  struct SceneContext {
    DesktopOutputs& outputs;
    SceneRoots& roots;
    AnimationClock& clock;
    EffectRegistry& effects;
    CloseSnapshots& closeSnapshots;
  };

} // namespace umbriel
