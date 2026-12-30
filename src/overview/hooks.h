#pragma once

#include <cstdint>
#include <functional>

namespace umbriel {

  enum class KeybindAction;
  class PointerHold;
  class View;
  class Workspace;
  class WorkspaceGroup;

  // A workspace swipe the opening overview takes over: `target` is where a release would land, the starting workspace
  // when it would snap back; `offset` is the swipe's position relative to it in rows. `group` is null when no swipe was
  // in flight.
  struct SwipePick {
    WorkspaceGroup* group = nullptr;
    Workspace* target = nullptr;
    double offset = 0;
    double velocity = 0; // rows/s
  };

  // What the overview asks of the parts of the compositor above it.
  struct OverviewHooks {
    struct Pointer {
      // What desiredCursor() answers may have changed.
      std::function<void()> cursorChanged;
      // Partial wheel notches belong to whatever took them so far.
      std::function<void()> dropWheelTravel;
      // Ends a window move or resize the pointer is running.
      std::function<void()> endGrab;
      // Windows lose the pointer: its focus and any constraint on it.
      std::function<void()> releaseWindows;
      std::function<void(View&)> warpTo;
      // The edge a card is held against, or what scrolls there, may have changed.
      std::function<void()> cardDragMoved;
      std::function<void()> cardDragEnded;
      // What a button held on the desktop does to a window.
      const PointerHold& hold;
    };
    // Pans the strip under a point by pointer travel.
    struct StripScroll {
      std::function<bool(double lx, double ly)> begin;
      std::function<void(double dx, double dy, uint32_t timeMsec)> update;
      std::function<void(bool cancelled, uint32_t timeMsec)> end;
    };

    Pointer pointer;
    StripScroll stripScroll;
    // Ends an in-flight workspace swipe without settling its slide.
    std::function<SwipePick()> takeSwipe;
    // Which windows are drawn changed, so clients may have to be suspended or woken.
    std::function<void()> drawnWindowsChanged;
    // Windows were hidden without a change to any of them.
    std::function<void()> windowsHidden;
    std::function<bool(KeybindAction)> runAction;
  };

} // namespace umbriel
