#pragma once

#include "focus/desktop.h"

namespace umbriel {

  class DesktopOutputs;
  class FocusManager;
  class HitTest;
  class PointerHold;

  // What input lands on: the outputs, what a point on them reaches, who gets the keyboard, and what a held button does.
  struct InputTargets {
    DesktopOutputs& outputs;
    Desktop desktop;
    const HitTest& hitTest;
    FocusManager& focus;
    PointerHold& hold;
  };

} // namespace umbriel
