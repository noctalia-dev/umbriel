#pragma once

#include <cstdint>

struct wlr_output_event_present;

namespace umbriel {

  // Plots an output's present interval and missed vblanks in Tracy. Does nothing in builds without it.
  class PresentationPlot {
  public:
#ifdef TRACY_ENABLE
    void record(const char* output, const wlr_output_event_present& event);

  private:
    const char* m_interval = nullptr;
    const char* m_vblanks = nullptr;
    int64_t m_lastNs = 0;
    unsigned m_lastSeq = 0;
#else
    void record(const char* /*output*/, const wlr_output_event_present& /*event*/) {}
#endif
  };

} // namespace umbriel
