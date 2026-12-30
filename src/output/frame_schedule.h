#pragma once

#include <algorithm>
#include <cstdint>

extern "C" {
#include <wlr/backend/session.h>
}

namespace umbriel {

  enum class OutputFrameFollowup {
    None,
    Schedule,
    RetryDelayed,
  };

  inline bool outputFrameAllowed(bool stopping, const wlr_session* session) {
    return !stopping && (session == nullptr || session->active);
  }

  inline OutputFrameFollowup
  outputFrameFollowup(bool stopping, const wlr_session* session, bool commitFailed, bool animationsActive) {
    if (!outputFrameAllowed(stopping, session)) {
      return OutputFrameFollowup::None;
    }
    if (commitFailed) {
      return OutputFrameFollowup::RetryDelayed;
    }
    return animationsActive ? OutputFrameFollowup::Schedule : OutputFrameFollowup::None;
  }

  // Delay before retrying a frame whose commit failed, given how many frame commits failed in a row before it. A
  // commit that loses the race with the previous one's flip_done (EBUSY) can usually go through about 1 ms later, in
  // time for the next vblank; failures that persist back off to one 60 Hz frame so a retry never spins.
  inline int frameRetryDelayMs(unsigned consecutiveFailures) { return 1 << std::min(consecutiveFailures, 4U); }

  // An ordinary frame commit never allows a modeset, so an output whose driver needs one would fail forever. Allow one
  // after this many failures in a row, about 30 ms, which leaves transient failures to the plain retry.
  inline constexpr unsigned kModesetAfterFailedFrames = 5;
  // Failures in a row, about a second, after which an output counts as unable to show frames.
  inline constexpr unsigned kStalledAfterFailedFrames = 64;
  // Keep the recovery stage active until the output has presented normally for this long. A KMS reset that succeeds
  // once and stalls again shortly afterward should escalate instead of repeating the same recovery forever.
  inline constexpr uint64_t kRecoveryStabilizesAfterMs = 5'000;
  // A restore that failed may be caused by a transient KMS state. Keep trying slowly without waiting for another
  // frame event, which a disabled output cannot produce.
  inline constexpr int kRecoveryRetryDelayMs = 2'000;

  enum class OutputRecoveryAction : uint8_t {
    None,
    ResetOutput,
    RecreateRenderer,
  };

  // A stalled output is recovered in two stages: cycle only that output's KMS state first, then rebuild the shared
  // renderer and allocator only if another stall proves that insufficient. Both operations preserve the compositor,
  // its clients, desktop membership, and the session lock.
  class OutputRecoveryPolicy {
  public:
    OutputRecoveryAction actionOnStall(uint64_t nowMsec) {
      if (m_phase != OutputRecoveryAction::None
          && m_stageAtMsec != 0
          && nowMsec >= m_stageAtMsec + kRecoveryStabilizesAfterMs) {
        reset();
      }
      if (m_phase == OutputRecoveryAction::None) {
        m_phase = OutputRecoveryAction::ResetOutput;
        m_stageAtMsec = nowMsec;
        return m_phase;
      }
      if (m_phase == OutputRecoveryAction::ResetOutput) {
        m_phase = OutputRecoveryAction::RecreateRenderer;
        m_stageAtMsec = nowMsec;
        return m_phase;
      }
      return OutputRecoveryAction::None;
    }

    OutputRecoveryAction escalateFailedReset(uint64_t nowMsec) {
      if (m_phase == OutputRecoveryAction::ResetOutput) {
        m_phase = OutputRecoveryAction::RecreateRenderer;
        m_stageAtMsec = nowMsec;
      }
      return m_phase;
    }

    // A recovery commit proves the backend accepted a frame, but only time without another stall ends the episode.
    void recordRecoveryCommit(uint64_t nowMsec) { m_stageAtMsec = nowMsec; }

    void reset() {
      m_phase = OutputRecoveryAction::None;
      m_stageAtMsec = 0;
    }

    OutputRecoveryAction phase() const { return m_phase; }

  private:
    OutputRecoveryAction m_phase = OutputRecoveryAction::None;
    uint64_t m_stageAtMsec = 0;
  };

  // An asynchronous page flip can pass the backend test and still fail at commit time. The generic frame retry must
  // submit one fresh regular state before another asynchronous attempt, otherwise a backend rejection can become a
  // self-sustaining retry loop.
  class TearingCommitRecovery {
  public:
    bool requestTearing(bool eligible) const { return eligible && !m_regularCommitPending; }
    bool regularCommitPending() const { return m_regularCommitPending; }

    void recordCommit(bool requestedTearing, bool succeeded) {
      if (requestedTearing && !succeeded) {
        m_regularCommitPending = true;
      } else if (!requestedTearing && succeeded) {
        m_regularCommitPending = false;
      }
    }

    void forceRegularCommit() { m_regularCommitPending = true; }

    void reset() { m_regularCommitPending = false; }

  private:
    bool m_regularCommitPending = false;
  };

} // namespace umbriel
