#pragma once

#include "config/config.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>

namespace umbriel {

  inline constexpr std::chrono::milliseconds kDwellClickFeedbackDuration{100};

  enum class DwellPhase : uint8_t {
    Idle,
    Armed,
    Delaying,
    Dwelling,
    ClickFeedback,
  };

  struct DwellPoint {
    double x = 0.0;
    double y = 0.0;
    bool operator==(const DwellPoint&) const = default;
  };

  struct DwellSingleClick {
    uint32_t button = 0;
    bool operator==(const DwellSingleClick&) const = default;
  };

  struct DwellDoubleClick {
    bool operator==(const DwellDoubleClick&) const = default;
  };

  struct DwellDragClick {
    bool pressed = false;
    bool operator==(const DwellDragClick&) const = default;
  };

  using DwellClickAction = std::variant<DwellSingleClick, DwellDoubleClick, DwellDragClick>;

  struct DwellClickState {
    bool enabled = false;
    DwellClickMode mode = DwellClickMode::Left;
    DwellClickMode defaultMode = DwellClickMode::Left;
    bool modeLocked = false;
    bool dragging = false;
    bool operator==(const DwellClickState&) const = default;
  };

  struct DwellVisualState {
    float dwellProgress = 0.0F;
    float clickedProgress = 0.0F;
    bool operator==(const DwellVisualState&) const = default;
  };

  // Accessibility dwell clicker state machine (ported from niri#4851).
  // Pure C++23 with no compositor dependencies so unit tests run standalone.
  class DwellClicker {
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit DwellClicker(Config::Input::DwellClick config = {});

    [[nodiscard]] bool isEnabled() const;
    [[nodiscard]] bool isActive() const;
    [[nodiscard]] bool isIdle() const;
    [[nodiscard]] bool isDragging() const { return m_dragging; }
    [[nodiscard]] DwellPhase phase() const { return m_phase; }
    [[nodiscard]] uint64_t timerSeq() const { return m_timerSeq; }
    [[nodiscard]] DwellClickState state() const;
    [[nodiscard]] bool areAnimationsOngoing() const;
    [[nodiscard]] std::optional<int> timerDurationMs() const;
    [[nodiscard]] std::optional<DwellVisualState> visualState(TimePoint now) const;
    [[nodiscard]] const Config::Input::DwellClick& config() const { return m_config; }

    void updateConfig(const Config::Input::DwellClick& config);
    void toggleEnabled();
    void setMode(DwellClickMode mode);
    void toggleLock();
    void cancelDrag();

    void onMotion(DwellPoint pos, TimePoint now);
    [[nodiscard]] std::optional<DwellClickAction> onTimer(TimePoint now);
    void onPhysicalButton(uint32_t button, bool pressed);

    void resetPending();
    void resetAll();

  private:
    void resetModeIfUnlocked();
    void clearDrag();
    void enterTimedPhase(DwellPhase phase, TimePoint now);
    [[nodiscard]] DwellClickAction triggerClick(TimePoint now);

    Config::Input::DwellClick m_config;
    std::optional<bool> m_enabledOverride;
    DwellClickMode m_mode = DwellClickMode::Left;
    bool m_modeLocked = false;
    bool m_dragging = false;
    DwellPhase m_phase = DwellPhase::Idle;
    std::optional<DwellPoint> m_anchor;
    std::optional<TimePoint> m_stageStartedAt;
    uint64_t m_timerSeq = 0;
  };

} // namespace umbriel
