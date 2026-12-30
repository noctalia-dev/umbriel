#pragma once

#include <algorithm>
#include <cstdint>

struct wl_event_source;
struct wlr_output;

namespace umbriel {

  // Delay before the next effect-only frame. 0 follows the output's refresh (schedule immediately); otherwise the
  // interval for max_fps minus the time already elapsed, at least 1 ms so a late timer never spins.
  inline uint64_t effectFrameDelayMs(int maxFps, uint64_t nowMsec, uint64_t lastEffectFrameMsec) {
    if (maxFps <= 0) {
      return 0;
    }
    const auto fps = static_cast<uint64_t>(maxFps);
    // Rounded up so the timer path never exceeds max_fps; a frame another source schedules may land up to 1 ms early.
    const uint64_t interval = (1000 + fps - 1) / fps;
    const uint64_t elapsed = nowMsec > lastEffectFrameMsec ? nowMsec - lastEffectFrameMsec : 0;
    return elapsed >= interval ? 1 : std::max<uint64_t>(1, interval - elapsed);
  }

  // Paces one output's effect frames at `effects.max_fps`, and supplies the ones nothing else asks for.
  class EffectCadence {
  public:
    explicit EffectCadence(wlr_output* output) : m_output(output) {}
    ~EffectCadence();

    EffectCadence(const EffectCadence&) = delete;
    EffectCadence& operator=(const EffectCadence&) = delete;

    // The next frame is an effect frame.
    void request();
    [[nodiscard]] bool takeRequest();
    // Whether a frame drawn now may advance effects.
    bool intervalElapsed(uint64_t nowMsec) const;
    void frameBegan(uint64_t nowMsec);
    // Requests a frame once the interval since the last effect frame has passed.
    void arm(uint64_t nowMsec);
    void disarm();

  private:
    static int onTimer(void* data);

    wlr_output* m_output;
    wl_event_source* m_timer = nullptr;
    uint64_t m_lastFrameMsec = 0;
    bool m_requested = false;
    bool m_armed = false;
  };

} // namespace umbriel
