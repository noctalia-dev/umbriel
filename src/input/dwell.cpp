#include "input/dwell.h"

// clang-format off
#include <linux/input-event-codes.h>
// clang-format on

#include <algorithm>
#include <cmath>

namespace umbriel {

  namespace {

    bool exceedsThreshold(DwellPoint a, DwellPoint b, double threshold) {
      return std::hypot(b.x - a.x, b.y - a.y) > threshold;
    }

  } // namespace

  DwellClicker::DwellClicker(Config::Input::DwellClick config)
      : m_config(std::move(config)), m_mode(m_config.defaultMode), m_modeLocked(m_config.modeLocked) {}

  bool DwellClicker::isEnabled() const { return m_enabledOverride.value_or(m_config.enabled); }

  bool DwellClicker::isActive() const { return m_phase == DwellPhase::Delaying || m_phase == DwellPhase::Dwelling; }

  bool DwellClicker::isIdle() const { return m_phase == DwellPhase::Idle && !m_anchor.has_value(); }

  DwellClickState DwellClicker::state() const {
    return DwellClickState{
        .enabled = isEnabled(),
        .mode = m_mode,
        .defaultMode = m_config.defaultMode,
        .modeLocked = m_modeLocked,
        .dragging = m_dragging,
    };
  }

  bool DwellClicker::areAnimationsOngoing() const {
    return m_config.indicator.enabled
        && isEnabled()
        && (m_phase == DwellPhase::Dwelling || m_phase == DwellPhase::ClickFeedback);
  }

  std::optional<int> DwellClicker::timerDurationMs() const {
    switch (m_phase) {
    case DwellPhase::Delaying:
      return m_config.delayMs;
    case DwellPhase::Dwelling:
      return std::max(m_config.dwellMs, 1);
    case DwellPhase::ClickFeedback:
      return static_cast<int>(kDwellClickFeedbackDuration.count());
    case DwellPhase::Idle:
    case DwellPhase::Armed:
      return std::nullopt;
    }
    return std::nullopt;
  }

  void DwellClicker::updateConfig(const Config::Input::DwellClick& config) {
    const Config::Input::DwellClick oldConfig = m_config;
    const bool wasEnabled = isEnabled();

    m_config = config;

    if (config.enabled != oldConfig.enabled) {
      m_enabledOverride.reset();
    }
    if (config.defaultMode != oldConfig.defaultMode && !m_dragging) {
      m_mode = config.defaultMode;
    }
    if (config.modeLocked != oldConfig.modeLocked) {
      m_modeLocked = config.modeLocked;
    }

    if (wasEnabled && !isEnabled()) {
      resetAll();
      return;
    }
    if (config.delayMs != oldConfig.delayMs
        || config.dwellMs != oldConfig.dwellMs
        || config.motionThreshold != oldConfig.motionThreshold) {
      resetPending();
    }
  }

  void DwellClicker::toggleEnabled() {
    const bool target = !isEnabled();
    m_enabledOverride = target;

    if (target) {
      resetPending();
    } else {
      resetAll();
    }
  }

  void DwellClicker::setMode(DwellClickMode mode) {
    if (m_mode == mode && !m_dragging) {
      return;
    }

    resetPending();
    clearDrag();
    m_mode = mode;
  }

  void DwellClicker::toggleLock() { m_modeLocked = !m_modeLocked; }

  void DwellClicker::cancelDrag() {
    if (m_dragging) {
      resetAll();
    }
  }

  void DwellClicker::onMotion(DwellPoint pos, TimePoint now) {
    if (!isEnabled()) {
      return;
    }

    if (!m_anchor.has_value()) {
      m_anchor = pos;
      if (m_phase == DwellPhase::Idle) {
        m_phase = DwellPhase::Armed;
      }
      return;
    }

    if (!exceedsThreshold(*m_anchor, pos, m_config.motionThreshold)) {
      return;
    }

    m_anchor = pos;
    const DwellPhase phase = m_config.delayMs > 0 ? DwellPhase::Delaying : DwellPhase::Dwelling;
    enterTimedPhase(phase, now);
  }

  std::optional<DwellClickAction> DwellClicker::onTimer(TimePoint now) {
    if (!isEnabled()) {
      return std::nullopt;
    }

    switch (m_phase) {
    case DwellPhase::Delaying:
      enterTimedPhase(DwellPhase::Dwelling, now);
      return std::nullopt;
    case DwellPhase::Dwelling:
      return triggerClick(now);
    case DwellPhase::ClickFeedback:
      m_phase = m_anchor.has_value() ? DwellPhase::Armed : DwellPhase::Idle;
      m_stageStartedAt.reset();
      return std::nullopt;
    case DwellPhase::Idle:
    case DwellPhase::Armed:
      return std::nullopt;
    }
    return std::nullopt;
  }

  void DwellClicker::onPhysicalButton(uint32_t button, bool pressed) {
    resetPending();
    if (button == BTN_LEFT && !pressed) {
      clearDrag();
    }
  }

  void DwellClicker::resetModeIfUnlocked() {
    if (!m_modeLocked) {
      m_mode = m_config.defaultMode;
    }
  }

  void DwellClicker::clearDrag() {
    if (m_dragging) {
      m_dragging = false;
      resetModeIfUnlocked();
    }
  }

  void DwellClicker::enterTimedPhase(DwellPhase phase, TimePoint now) {
    m_phase = phase;
    ++m_timerSeq;
    if (phase == DwellPhase::Dwelling || phase == DwellPhase::ClickFeedback) {
      m_stageStartedAt = now;
    } else {
      m_stageStartedAt.reset();
    }
  }

  void DwellClicker::resetPending() {
    m_anchor.reset();
    m_phase = DwellPhase::Idle;
    m_stageStartedAt.reset();
  }

  void DwellClicker::resetAll() {
    resetPending();
    clearDrag();
  }

  DwellClickAction DwellClicker::triggerClick(TimePoint now) {
    DwellClickAction action = DwellSingleClick{BTN_LEFT};
    switch (m_mode) {
    case DwellClickMode::Left:
      action = DwellSingleClick{BTN_LEFT};
      break;
    case DwellClickMode::Right:
      action = DwellSingleClick{BTN_RIGHT};
      break;
    case DwellClickMode::Middle:
      action = DwellSingleClick{BTN_MIDDLE};
      break;
    case DwellClickMode::Double:
      action = DwellDoubleClick{};
      break;
    case DwellClickMode::Drag:
      if (m_dragging) {
        m_dragging = false;
        action = DwellDragClick{false};
      } else {
        m_dragging = true;
        action = DwellDragClick{true};
      }
      break;
    }

    // Require pointer movement beyond the threshold before starting the next dwell.
    m_anchor.reset();

    if (!m_dragging) {
      resetModeIfUnlocked();
    }

    enterTimedPhase(DwellPhase::ClickFeedback, now);

    return action;
  }

  std::optional<DwellVisualState> DwellClicker::visualState(TimePoint now) const {
    if (!m_config.indicator.enabled || !isEnabled() || !m_stageStartedAt.has_value()) {
      return std::nullopt;
    }

    const double elapsedMs =
        std::chrono::duration<double, std::milli>(std::max(now - *m_stageStartedAt, Clock::duration::zero())).count();

    switch (m_phase) {
    case DwellPhase::Dwelling: {
      const double totalMs = static_cast<double>(std::max(m_config.dwellMs, 1));
      const float progress = static_cast<float>(std::clamp(elapsedMs / totalMs, 0.0, 1.0));
      return DwellVisualState{.dwellProgress = progress, .clickedProgress = 0.0F};
    }
    case DwellPhase::ClickFeedback: {
      const double totalMs = static_cast<double>(kDwellClickFeedbackDuration.count());
      const float progress = static_cast<float>(std::clamp(elapsedMs / totalMs, 0.0, 1.0));
      return DwellVisualState{.dwellProgress = 1.0F, .clickedProgress = progress};
    }
    case DwellPhase::Idle:
    case DwellPhase::Armed:
    case DwellPhase::Delaying:
      return std::nullopt;
    }
    return std::nullopt;
  }

} // namespace umbriel
