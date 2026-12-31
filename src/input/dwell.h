#pragma once

#include "config/input.h"
#include "scene/dwell_indicator.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>

namespace umbriel {

  inline constexpr int kDwellDelayMs = 150;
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

  // Decides when a pointer held still clicks, and with what. Knows nothing of the seat: the caller sends the buttons.
  class DwellClicker {
  public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit DwellClicker(const InputConfig::DwellClick& config = {});

    bool isEnabled() const;
    bool isDragging() const { return m_dragging; }
    DwellPhase phase() const { return m_phase; }
    uint64_t timerSeq() const { return m_timerSeq; }
    DwellClickState state() const;
    bool areAnimationsOngoing() const;
    std::optional<int> timerDurationMs() const;
    std::optional<DwellVisualState> visualState(TimePoint now) const;

    // These return whether they ended a drag, whose button the caller must then release.
    bool updateConfig(const InputConfig::DwellClick& config);
    bool toggleEnabled();
    bool setMode(DwellClickMode mode);
    void toggleLock();
    bool cancelDrag();

    void onMotion(DwellPoint pos, TimePoint now);
    [[nodiscard]] std::optional<DwellClickAction> onTimer(TimePoint now);
    // Returns whether it ended a drag, like the calls above.
    [[nodiscard]] bool onPhysicalButton(uint32_t button, bool pressed);

    void resetPending();
    bool resetAll();

  private:
    void resetModeIfUnlocked();
    bool clearDrag();
    void enterTimedPhase(DwellPhase phase, TimePoint now);
    [[nodiscard]] DwellClickAction triggerClick(TimePoint now);

    InputConfig::DwellClick m_config;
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
