#pragma once

#include "output/frame_schedule.h"

#include <functional>
#include <wayland-server-core.h>

namespace umbriel {

  class DesktopOutput;

  // Brings back an output whose display refuses frames or power, in the stages OutputRecoveryPolicy picks.
  class OutputRecovery {
  public:
    struct Hooks {
      std::function<bool()> cutPower;
      // Reports the outcome through restored() or restoreFailed().
      std::function<bool()> restorePower;
      // Replaces the renderer and allocator all outputs share, and cycles the outputs around it.
      std::function<void()> rebuildRenderer;
    };

    OutputRecovery(const DesktopOutput& output, Hooks hooks);
    ~OutputRecovery();

    OutputRecovery(const OutputRecovery&) = delete;
    OutputRecovery& operator=(const OutputRecovery&) = delete;

    // The display keeps refusing frames. Runs the next stage once the frame being handled has unwound.
    void stalled();
    // A dark output draws no frame that could fail, so only a timer tries again.
    void restoreFailed();
    void restored();
    // Forgets the stages already tried and any attempt still waiting.
    void reset();
    // Commits were refused while another session held the seat. Runs a waiting attempt now.
    void sessionActivated();

  private:
    static int onTimer(void* data);
    void attempt();
    void arm(int ms);
    void disarm();

    const DesktopOutput& m_output;
    Hooks m_hooks;
    OutputRecoveryPolicy m_policy;
    // The stage the timer runs. None restores power that could not be restored before.
    OutputRecoveryAction m_pending = OutputRecoveryAction::None;
    bool m_armed = false;
    wl_event_source* m_timer;
  };

} // namespace umbriel
