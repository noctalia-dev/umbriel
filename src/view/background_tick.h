#pragma once

#include <cstdint>
#include <optional>

namespace umbriel {

  // Paces the frames a hidden client draws in the background.
  class BackgroundTick {
  public:
    // True when a frame is due at `nowMsec`; `remaining` is the time to the next.
    bool advance(int64_t nowMsec, int interval, int& remaining) {
      bool due = false;
      if (!m_lastMsec) {
        m_lastMsec = nowMsec;
      } else if (nowMsec >= *m_lastMsec + interval) {
        due = true;
        *m_lastMsec += interval;
        if (nowMsec >= *m_lastMsec + interval) {
          *m_lastMsec = nowMsec;
        }
      }
      remaining = static_cast<int>(*m_lastMsec + interval - nowMsec);
      return due;
    }
    void stop() { m_lastMsec.reset(); }

  private:
    std::optional<int64_t> m_lastMsec;
  };

} // namespace umbriel
