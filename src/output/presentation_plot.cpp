#include "output/presentation_plot.h"

#ifdef TRACY_ENABLE

#include "core/tracy.h"
#include "wlr.h"

#include <format>
#include <set>
#include <string>

namespace umbriel {

  namespace {
    // Tracy keeps a plot's name pointer and reads it while a capture runs, so
    // the per-output names live for the rest of the process.
    const char* plotName(std::string name) {
      static std::set<std::string> names;
      return names.insert(std::move(name)).first->c_str();
    }
  } // namespace

  void PresentationPlot::record(const char* output, const wlr_output_event_present& event) {
    if (!event.presented) {
      return;
    }
    if (m_interval == nullptr) {
      m_interval = plotName(std::format("{} present interval ms", output));
      m_vblanks = plotName(std::format("{} vblanks per present", output));
    }
    const int64_t whenNs = static_cast<int64_t>(event.when.tv_sec) * 1'000'000'000 + event.when.tv_nsec;
    if (m_lastNs != 0) {
      TracyPlot(m_interval, static_cast<double>(whenNs - m_lastNs) / 1e6);
    }
    // Above 1 while frames keep coming, the output repeated a vblank: a missed frame.
    if (event.seq != 0 && m_lastSeq != 0) {
      TracyPlot(m_vblanks, static_cast<int64_t>(event.seq - m_lastSeq));
    }
    m_lastNs = whenNs;
    m_lastSeq = event.seq;
  }

} // namespace umbriel

#endif
