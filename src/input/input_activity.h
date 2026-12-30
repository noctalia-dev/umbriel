#pragma once

#include "core/seat_focus.h"

#include <functional>
#include <utility>

struct wlr_idle_notifier_v1;

namespace umbriel {

  // Tells idle clients that the user is there.
  class InputActivity {
  public:
    InputActivity(wlr_idle_notifier_v1* notifier, const SeatFocus& seat, std::function<void()> wakeOutputs)
        : m_notifier(notifier), m_seat(seat), m_wakeOutputs(std::move(wakeOutputs)) {}

    InputActivity(const InputActivity&) = delete;
    InputActivity& operator=(const InputActivity&) = delete;

    // Input that continues something, such as a release or a repeat, resets the idle timers.
    void noteContinued();
    // A new press or motion also wakes outputs that were powered off through a DPMS action.
    void noteStarted();

  private:
    wlr_idle_notifier_v1* m_notifier;
    const SeatFocus& m_seat;
    std::function<void()> m_wakeOutputs;
  };

} // namespace umbriel
