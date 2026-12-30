#pragma once

#include <cstdint>
#include <wayland-server-core.h>

namespace umbriel {

  class DesktopOutput;

  // When an output whose frame could not be shown tries again, and what it needs by then.
  class FrameRetry {
  public:
    enum class Outcome : uint8_t {
      Retrying,
      // An ordinary frame commit never modesets, so an output whose driver needs one would fail forever.
      NeedsModeset,
      // Not even that helped. Reported once.
      Stalled,
    };

    explicit FrameRetry(const DesktopOutput& output);
    ~FrameRetry();

    FrameRetry(const FrameRetry&) = delete;
    FrameRetry& operator=(const FrameRetry&) = delete;

    // Asks for a frame in `ms`, unless one begins earlier. False when it could not be arranged.
    [[nodiscard]] bool requestFrameIn(int ms) const;
    void frameBegan() const { (void)requestFrameIn(0); }
    // Paces the next attempt after a failed commit.
    Outcome failed();
    void succeeded() { m_failures = 0; }
    bool failing() const { return m_failures != 0; }
    // Whether the display keeps refusing frames.
    bool stalled() const;

  private:
    static int onTimer(void* data);

    const DesktopOutput& m_output;
    unsigned m_failures = 0; // frame commits failed in a row
    wl_event_source* m_timer;
  };

} // namespace umbriel
