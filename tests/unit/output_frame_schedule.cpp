#include "check.h"
#include "output/frame_schedule.h"

using umbriel::frameRetryDelayMs;
using umbriel::kRecoveryStabilizesAfterMs;
using umbriel::OutputFrameFollowup;
using umbriel::outputFrameFollowup;
using umbriel::OutputRecoveryAction;
using umbriel::OutputRecoveryPolicy;
using umbriel::TearingCommitRecovery;

UMBRIEL_TEST(nestedBackendCanScheduleFrames) {
  CHECK_EQ(outputFrameFollowup(false, nullptr, false, true), OutputFrameFollowup::Schedule);
}

UMBRIEL_TEST(activeNativeSessionCanScheduleFrames) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, false, true), OutputFrameFollowup::Schedule);
}

UMBRIEL_TEST(inactiveNativeSessionCannotScheduleFrames) {
  wlr_session session{};
  session.active = false;
  CHECK_EQ(outputFrameFollowup(false, &session, false, true), OutputFrameFollowup::None);
}

UMBRIEL_TEST(stoppingCompositorCannotScheduleFrames) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(true, &session, false, true), OutputFrameFollowup::None);
}

UMBRIEL_TEST(failedCommitUsesDelayedRetry) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, true, false), OutputFrameFollowup::RetryDelayed);
}

UMBRIEL_TEST(failedAnimatedFrameDoesNotScheduleImmediately) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, true, true), OutputFrameFollowup::RetryDelayed);
}

UMBRIEL_TEST(outputRecoveryCyclesTheOutputBeforeRecreatingTheRenderer) {
  OutputRecoveryPolicy policy;

  CHECK_EQ(policy.actionOnStall(1'000), OutputRecoveryAction::ResetOutput);
  CHECK_EQ(policy.phase(), OutputRecoveryAction::ResetOutput);
  CHECK_EQ(policy.actionOnStall(2'000), OutputRecoveryAction::RecreateRenderer);
  CHECK_EQ(policy.phase(), OutputRecoveryAction::RecreateRenderer);
  CHECK_EQ(policy.actionOnStall(3'000), OutputRecoveryAction::None);
}

UMBRIEL_TEST(failedOutputResetEscalatesImmediately) {
  OutputRecoveryPolicy policy;

  CHECK_EQ(policy.actionOnStall(1'000), OutputRecoveryAction::ResetOutput);
  CHECK_EQ(policy.escalateFailedReset(), OutputRecoveryAction::RecreateRenderer);
  CHECK_EQ(policy.phase(), OutputRecoveryAction::RecreateRenderer);
}

UMBRIEL_TEST(outputRecoveryNeedsStableTimeBeforeStartingOver) {
  OutputRecoveryPolicy policy;

  CHECK_EQ(policy.actionOnStall(1'000), OutputRecoveryAction::ResetOutput);
  policy.recordRecoveryCommit(1'000);
  policy.recordSuccessfulFrame(1'000 + kRecoveryStabilizesAfterMs - 1);
  CHECK_EQ(policy.phase(), OutputRecoveryAction::ResetOutput);
  policy.recordSuccessfulFrame(1'000 + kRecoveryStabilizesAfterMs);
  CHECK_EQ(policy.phase(), OutputRecoveryAction::None);
  CHECK_EQ(policy.actionOnStall(2'000), OutputRecoveryAction::ResetOutput);
}

UMBRIEL_TEST(outputRecoveryStartsOverAfterAStableIdlePeriod) {
  OutputRecoveryPolicy stalled;
  CHECK_EQ(stalled.actionOnStall(1'000), OutputRecoveryAction::ResetOutput);
  stalled.recordRecoveryCommit(1'000);
  CHECK_EQ(stalled.actionOnStall(1'000 + kRecoveryStabilizesAfterMs - 1), OutputRecoveryAction::RecreateRenderer);

  OutputRecoveryPolicy policy;
  CHECK_EQ(policy.actionOnStall(1'000), OutputRecoveryAction::ResetOutput);
  policy.recordRecoveryCommit(1'000);
  CHECK_EQ(policy.actionOnStall(1'000 + kRecoveryStabilizesAfterMs), OutputRecoveryAction::ResetOutput);
}

UMBRIEL_TEST(failedFrameRetriesSoonThenBacksOff) {
  CHECK_EQ(frameRetryDelayMs(0), 1);
  CHECK_EQ(frameRetryDelayMs(1), 2);
  CHECK_EQ(frameRetryDelayMs(2), 4);
  CHECK_EQ(frameRetryDelayMs(3), 8);
  CHECK_EQ(frameRetryDelayMs(4), 16);
  CHECK_EQ(frameRetryDelayMs(1000), 16);
}

UMBRIEL_TEST(idleSuccessfulFrameNeedsNoFollowup) {
  wlr_session session{};
  session.active = true;
  CHECK_EQ(outputFrameFollowup(false, &session, false, false), OutputFrameFollowup::None);
}

UMBRIEL_TEST(failedTearingCommitForcesARegularRecoveryCommit) {
  TearingCommitRecovery recovery;

  CHECK(recovery.requestTearing(true));
  recovery.recordCommit(true, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));
}

UMBRIEL_TEST(failedRegularRecoveryStaysRegularUntilItSucceeds) {
  TearingCommitRecovery recovery;
  recovery.recordCommit(true, false);
  recovery.recordCommit(false, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));

  recovery.recordCommit(false, true);
  CHECK(!recovery.regularCommitPending());
  CHECK(recovery.requestTearing(true));
}

UMBRIEL_TEST(rejectedTearingTestKeepsFailedRegularFallbackOnTheRegularPath) {
  TearingCommitRecovery recovery;
  recovery.forceRegularCommit();
  recovery.recordCommit(false, false);

  CHECK(recovery.regularCommitPending());
  CHECK(!recovery.requestTearing(true));

  recovery.recordCommit(false, true);
  CHECK(recovery.requestTearing(true));
}

UMBRIEL_TEST(ineligibleFramesNeverRequestTearing) {
  TearingCommitRecovery recovery;
  CHECK(!recovery.requestTearing(false));
  recovery.recordCommit(false, true);
  CHECK(!recovery.regularCommitPending());
}

UMBRIEL_TEST(effectFrameDelayFollowsRefreshOrCapsAtMaxFps) {
  CHECK_EQ(umbriel::effectFrameDelayMs(0, 1000, 990), uint64_t{0});
  CHECK_EQ(umbriel::effectFrameDelayMs(60, 1000, 1000), uint64_t{17});
  CHECK_EQ(umbriel::effectFrameDelayMs(60, 1010, 1000), uint64_t{7});
  CHECK_EQ(umbriel::effectFrameDelayMs(60, 1100, 1000), uint64_t{1});
  CHECK_EQ(umbriel::effectFrameDelayMs(1, 1000, 1000), uint64_t{1000});
}

UMBRIEL_TEST(effectFrameDelayWaitsAFullIntervalWhenTheLastFrameIsAhead) {
  CHECK_EQ(umbriel::effectFrameDelayMs(60, 990, 1000), uint64_t{17});
}

UMBRIEL_TEST(effectFrameDelayNeverDropsBelowOneMillisecond) {
  CHECK_EQ(umbriel::effectFrameDelayMs(2000, 1000, 1000), uint64_t{1});
}

UMBRIEL_TEST(latestVblankFollowsTheCadenceOfThePastPresentation) {
  CHECK_EQ(umbriel::latestVblankNs(1000, 0, 10), uint64_t{0});
  CHECK_EQ(umbriel::latestVblankNs(1000, 900, 0), uint64_t{0});
  CHECK_EQ(umbriel::latestVblankNs(1035, 1000, 10), uint64_t{1030});
  CHECK_EQ(umbriel::latestVblankNs(1000, 1005, 10), uint64_t{1005});
}

UMBRIEL_TEST(latestVblankIgnoresAPresentationClockRunningAhead) {
  constexpr uint64_t kMs = 1'000'000;
  constexpr uint64_t kRefresh = 3'570'000;
  constexpr uint64_t kAhead = 247 * kMs;
  // An idle output starts an animation, then its first frame is presented with a timestamp 247 ms in the future.
  const uint64_t start = 10'000 * kMs;
  const uint64_t firstTick = umbriel::latestVblankNs(start, start - 5'000 * kMs + kAhead, kRefresh);
  const uint64_t next = start + kRefresh;
  const uint64_t sample = umbriel::latestVblankNs(next, next + kAhead, kRefresh);
  const uint64_t secondTick = sample != 0 ? sample : next;
  CHECK(secondTick - firstTick <= 2 * kRefresh);
}

int main() { return RUN_TESTS(); }
