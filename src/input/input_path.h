#pragma once

namespace umbriel {

  class Bindings;
  class GlobalShortcuts;
  class InputActivity;
  class InputCapture;
  class ScreenshotSelection;
  class Seat;

  // What an input event passes, in order: it marks the user active, an input capture or a screenshot selection may take
  // it, a bind may consume it, then a shortcut an application registered, and otherwise the seat delivers it to a
  // client.
  struct InputPath {
    InputActivity& activity;
    InputCapture& capture;
    ScreenshotSelection& selection;
    Bindings& bindings;
    GlobalShortcuts& shortcuts;
    Seat& seat;
  };

} // namespace umbriel
