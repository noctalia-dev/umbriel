#pragma once

#include <cstdint>

struct wlr_cursor;

namespace umbriel {

  class Gestures;
  class Workspace;

  // Pans a scrolling strip along with the pointer.
  class StripPan {
  public:
    StripPan(const wlr_cursor& pointer, Gestures& gestures) : m_pointer(pointer), m_gestures(gestures) {}

    StripPan(const StripPan&) = delete;
    StripPan& operator=(const StripPan&) = delete;

    // Takes hold of `workspace`'s strip, or the one under the pointer when it is null. False when nothing scrolls
    // there.
    bool begin(Workspace* workspace);
    // The pan starts from where the pointer is now.
    void anchor();
    void motion(uint32_t timeMsec);
    // Travel that happened before the pan took hold.
    void catchUp(double dx, double dy, uint32_t timeMsec);
    void end(bool cancelled, uint32_t timeMsec);

  private:
    const wlr_cursor& m_pointer;
    Gestures& m_gestures;
    double m_lastX = 0;
    double m_lastY = 0;
  };

} // namespace umbriel
