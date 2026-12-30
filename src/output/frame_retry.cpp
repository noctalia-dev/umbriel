#include "output/frame_retry.h"

#include "core/log.h"
#include "output/frame_schedule.h"
#include "scene/desktop_output.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  FrameRetry::FrameRetry(const DesktopOutput& output)
      : m_output(output), m_timer(wl_event_loop_add_timer(output.wlr()->event_loop, onTimer, this)) {}

  FrameRetry::~FrameRetry() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  int FrameRetry::onTimer(void* data) {
    const auto* self = static_cast<FrameRetry*>(data);
    if (self->m_output.framesAllowed()) {
      wlr_output_schedule_frame(self->m_output.wlr());
    }
    return 0;
  }

  bool FrameRetry::requestFrameIn(int ms) const {
    return m_timer != nullptr && wl_event_source_timer_update(m_timer, ms) == 0;
  }

  bool FrameRetry::stalled() const { return m_failures >= kStalledAfterFailedFrames; }

  FrameRetry::Outcome FrameRetry::failed() {
    (void)requestFrameIn(frameRetryDelayMs(m_failures));
    ++m_failures;
    if (m_failures == kModesetAfterFailedFrames) {
      return Outcome::NeedsModeset;
    }
    if (m_failures == kStalledAfterFailedFrames) {
      kLog.error("output '{}': still cannot show frames after allowing a modeset", m_output.wlr()->name);
      return Outcome::Stalled;
    }
    return Outcome::Retrying;
  }

} // namespace umbriel
