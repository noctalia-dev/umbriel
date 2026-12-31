#include "input/dwell.h"

#include "check.h"

// clang-format off
#include <linux/input-event-codes.h>
// clang-format on

#include <chrono>

using umbriel::DwellClickAction;
using umbriel::DwellClicker;
using umbriel::DwellClickMode;
using umbriel::DwellDoubleClick;
using umbriel::DwellDragClick;
using umbriel::DwellPhase;
using umbriel::DwellPoint;
using umbriel::DwellSingleClick;
using umbriel::DwellVisualState;
using umbriel::InputConfig;

namespace {

  InputConfig::DwellClick enabledConfig() {
    InputConfig::DwellClick cfg;
    cfg.enabled = true;
    return cfg;
  }

  DwellClicker::TimePoint ms(int64_t millis) { return DwellClicker::TimePoint{} + std::chrono::milliseconds(millis); }

} // namespace

UMBRIEL_TEST(armingAndThreshold) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);

  dc.onMotion(DwellPoint{100.0, 100.0}, t);
  CHECK(dc.phase() == DwellPhase::Armed);

  // Jitter within threshold stays Armed.
  dc.onMotion(DwellPoint{103.0, 104.0}, t);
  CHECK(dc.phase() == DwellPhase::Armed);

  // Exceeding threshold starts Delaying.
  dc.onMotion(DwellPoint{106.0, 100.0}, t);
  CHECK(dc.phase() == DwellPhase::Delaying);
}

UMBRIEL_TEST(delayAndDwellClick) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);

  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(dc.phase() == DwellPhase::Delaying);

  CHECK(!dc.onTimer(t).has_value());
  CHECK(dc.phase() == DwellPhase::Dwelling);

  const auto action = dc.onTimer(t);
  CHECK(action.has_value());
  CHECK(*action == DwellClickAction{DwellSingleClick{BTN_LEFT}});
  CHECK(dc.phase() == DwellPhase::ClickFeedback);

  // ClickFeedback finishes back to Idle until pointer moves past threshold.
  CHECK(!dc.onTimer(t).has_value());
  CHECK(dc.phase() == DwellPhase::Idle);

  // First motion after click only arms; second motion exceeding threshold starts next dwell.
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(dc.phase() == DwellPhase::Armed);
  dc.onMotion(DwellPoint{20.0, 0.0}, t);
  CHECK(dc.phase() == DwellPhase::Delaying);
}

UMBRIEL_TEST(doubleClickMode) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);
  dc.setMode(DwellClickMode::Double);

  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());

  const auto action = dc.onTimer(t);
  CHECK(action.has_value());
  CHECK(*action == DwellClickAction{DwellDoubleClick{}});
  CHECK(dc.state().mode == DwellClickMode::Left);
}

UMBRIEL_TEST(modeResetUnlessLocked) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);
  dc.setMode(DwellClickMode::Right);

  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  const auto rightAction = dc.onTimer(t);
  CHECK(rightAction.has_value());
  CHECK(*rightAction == DwellClickAction{DwellSingleClick{BTN_RIGHT}});
  CHECK(dc.state().mode == DwellClickMode::Left);

  dc.toggleLock();
  dc.setMode(DwellClickMode::Middle);
  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  const auto middleAction = dc.onTimer(t);
  CHECK(middleAction.has_value());
  CHECK(*middleAction == DwellClickAction{DwellSingleClick{BTN_MIDDLE}});
  CHECK(dc.state().mode == DwellClickMode::Middle);
}

UMBRIEL_TEST(twoDwellDragAndCancelMidDrag) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);
  dc.setMode(DwellClickMode::Drag);

  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  const auto pressAction = dc.onTimer(t);
  CHECK(pressAction.has_value());
  CHECK(*pressAction == DwellClickAction{DwellDragClick{true}});
  CHECK(dc.isDragging());
  CHECK(dc.state().mode == DwellClickMode::Drag);

  dc.onMotion(DwellPoint{50.0, 50.0}, t);
  dc.onMotion(DwellPoint{60.0, 50.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  const auto releaseAction = dc.onTimer(t);
  CHECK(releaseAction.has_value());
  CHECK(*releaseAction == DwellClickAction{DwellDragClick{false}});
  CHECK(!dc.isDragging());
  CHECK(dc.state().mode == DwellClickMode::Left);

  dc.setMode(DwellClickMode::Drag);
  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  CHECK(dc.onTimer(t).has_value());
  CHECK(dc.isDragging());

  CHECK(dc.setMode(DwellClickMode::Left));
  CHECK(!dc.isDragging());
  CHECK(!dc.cancelDrag());
}

UMBRIEL_TEST(physicalClickCancelsPendingAndSyncsDrag) {
  DwellClicker dc(enabledConfig());
  const auto t = ms(0);

  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(dc.phase() == DwellPhase::Delaying);

  CHECK(!dc.onPhysicalButton(BTN_LEFT, true));
  CHECK(dc.phase() == DwellPhase::Idle);

  dc.setMode(DwellClickMode::Drag);
  dc.onMotion(DwellPoint{0.0, 0.0}, t);
  dc.onMotion(DwellPoint{10.0, 0.0}, t);
  CHECK(!dc.onTimer(t).has_value());
  CHECK(dc.onTimer(t).has_value());
  CHECK(dc.isDragging());

  // The caller has to release the button that the drag still holds.
  CHECK(dc.onPhysicalButton(BTN_LEFT, false));
  CHECK(!dc.isDragging());
  CHECK(dc.state().mode == DwellClickMode::Left);
}

UMBRIEL_TEST(configReloadOverridesRuntimeToggleOnlyWhenEnabledChanges) {
  DwellClicker dc;
  CHECK(!dc.isEnabled());

  dc.toggleEnabled();
  CHECK(dc.isEnabled());

  InputConfig::DwellClick cfg;
  cfg.dwellMs = 400;
  dc.updateConfig(cfg);
  CHECK(dc.isEnabled());

  cfg.enabled = true;
  dc.updateConfig(cfg);
  CHECK(dc.isEnabled());

  cfg.enabled = false;
  dc.updateConfig(cfg);
  CHECK(!dc.isEnabled());
}

UMBRIEL_TEST(visualStateProgressRestartAndDisable) {
  auto cfg = enabledConfig();
  cfg.dwellMs = 500;
  DwellClicker dc(cfg);

  const auto t0 = ms(10000);
  CHECK(!dc.visualState(t0).has_value());
  CHECK(!dc.areAnimationsOngoing());

  dc.onMotion(DwellPoint{0.0, 0.0}, t0);
  dc.onMotion(DwellPoint{10.0, 0.0}, t0);
  CHECK(dc.phase() == DwellPhase::Delaying);
  CHECK(!dc.areAnimationsOngoing());
  CHECK(!dc.visualState(t0).has_value());

  CHECK(!dc.onTimer(t0).has_value());
  CHECK(dc.areAnimationsOngoing());
  CHECK(dc.visualState(t0) == (DwellVisualState{0.0F, 0.0F}));
  CHECK(dc.visualState(ms(10250)) == (DwellVisualState{0.5F, 0.0F}));

  // Jitter inside threshold must not reset timerSeq or stageStartedAt.
  const auto tMid = ms(10250);
  const uint64_t seqBefore = dc.timerSeq();
  dc.onMotion(DwellPoint{11.0, 0.0}, tMid);
  CHECK_EQ(dc.timerSeq(), seqBefore);
  CHECK(dc.visualState(tMid) == (DwellVisualState{0.5F, 0.0F}));

  dc.onMotion(DwellPoint{30.0, 0.0}, tMid);
  CHECK(dc.timerSeq() != seqBefore);
  CHECK(dc.phase() == DwellPhase::Delaying);
  CHECK(!dc.visualState(tMid).has_value());

  CHECK(!dc.onTimer(tMid).has_value());
  CHECK(dc.visualState(tMid) == (DwellVisualState{0.0F, 0.0F}));

  const auto t1 = ms(10750);
  CHECK(dc.onTimer(t1).has_value());
  CHECK(dc.areAnimationsOngoing());
  CHECK(dc.visualState(ms(10800)) == (DwellVisualState{1.0F, 0.5F}));

  cfg.enabled = false;
  dc.updateConfig(cfg);
  CHECK(!dc.areAnimationsOngoing());
  CHECK(!dc.visualState(ms(10800)).has_value());
}

int main() { return RUN_TESTS(); }
