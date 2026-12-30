#include "output/output_recovery.h"

#include "core/log.h"
#include "scene/desktop_output.h"
#include "wlr.h"

#include <cstdint>
#include <ctime>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    // A zero delay would disarm the timer instead.
    constexpr int kNextDispatchMs = 1;

    uint64_t nowMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }
  } // namespace

  OutputRecovery::OutputRecovery(const DesktopOutput& output, Hooks hooks)
      : m_output(output), m_hooks(std::move(hooks)),
        m_timer(wl_event_loop_add_timer(output.wlr()->event_loop, onTimer, this)) {}

  OutputRecovery::~OutputRecovery() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void OutputRecovery::arm(int ms) {
    m_armed = m_timer != nullptr && wl_event_source_timer_update(m_timer, ms) == 0;
    if (!m_armed) {
      kLog.error("output '{}': could not schedule output recovery", m_output.wlr()->name);
    }
  }

  void OutputRecovery::disarm() {
    m_pending = OutputRecoveryAction::None;
    if (std::exchange(m_armed, false)) {
      wl_event_source_timer_update(m_timer, 0);
    }
  }

  void OutputRecovery::stalled() {
    if (m_armed || !m_output.desktopEnabled() || m_output.dpmsOff()) {
      return;
    }
    m_pending = m_policy.actionOnStall(nowMsec());
    if (m_pending != OutputRecoveryAction::None) {
      arm(kNextDispatchMs);
    }
  }

  void OutputRecovery::restoreFailed() {
    m_pending = OutputRecoveryAction::None;
    arm(kRecoveryRetryDelayMs);
  }

  void OutputRecovery::restored() {
    m_policy.recordRecoveryCommit(nowMsec());
    disarm();
  }

  void OutputRecovery::reset() {
    m_policy.reset();
    disarm();
  }

  void OutputRecovery::sessionActivated() {
    if (m_armed) {
      arm(kNextDispatchMs);
    }
  }

  int OutputRecovery::onTimer(void* data) {
    auto* self = static_cast<OutputRecovery*>(data);
    self->m_armed = false;
    self->attempt();
    return 0;
  }

  void OutputRecovery::attempt() {
    if (!m_output.desktopEnabled() || m_output.dpmsOff()) {
      reset();
      return;
    }
    if (!m_output.framesAllowed()) {
      arm(kRecoveryRetryDelayMs);
      return;
    }
    const char* name = m_output.wlr()->name;
    switch (std::exchange(m_pending, OutputRecoveryAction::None)) {
    case OutputRecoveryAction::None:
      kLog.warn("output '{}': retrying failed output restore", name);
      (void)m_hooks.restorePower();
      break;
    case OutputRecoveryAction::ResetOutput:
      kLog.warn("output '{}': cycling the stalled output", name);
      if (m_hooks.cutPower() && m_hooks.restorePower()) {
        break;
      }
      if (!m_output.framesAllowed()) {
        m_pending = OutputRecoveryAction::ResetOutput;
        arm(kRecoveryRetryDelayMs);
        break;
      }
      m_policy.escalateFailedReset(nowMsec());
      kLog.warn("output '{}': output cycle failed; recreating renderer and allocator", name);
      m_hooks.rebuildRenderer();
      break;
    case OutputRecoveryAction::RecreateRenderer:
      kLog.warn("output '{}': cycling was not sufficient; recreating renderer and allocator", name);
      m_hooks.rebuildRenderer();
      break;
    }
  }

} // namespace umbriel
