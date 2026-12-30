#include "input/strip_pan.h"

#include "input/gestures.h"
#include "wlr.h"

namespace umbriel {

  bool StripPan::begin(Workspace* workspace) {
    return workspace != nullptr ? m_gestures.beginPointerScroll(workspace)
                                : m_gestures.beginPointerScroll(m_pointer.x, m_pointer.y);
  }

  void StripPan::anchor() {
    m_lastX = m_pointer.x;
    m_lastY = m_pointer.y;
  }

  void StripPan::motion(uint32_t timeMsec) {
    catchUp(m_pointer.x - m_lastX, m_pointer.y - m_lastY, timeMsec);
    anchor();
  }

  void StripPan::catchUp(double dx, double dy, uint32_t timeMsec) { m_gestures.updatePointerScroll(dx, dy, timeMsec); }

  void StripPan::end(bool cancelled, uint32_t timeMsec) { m_gestures.endPointerScroll(cancelled, timeMsec); }

} // namespace umbriel
