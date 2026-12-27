#pragma once

#include <array>
#include <cstdlib>
#include <string_view>

namespace umbriel {

  // A fixed opaque color distinguishes compositor frames from the console in
  // handoff captures. Never retain client pixels or load assets across sessions.
  inline std::array<float, 4> handoffBackdrop(std::array<float, 4> fallback) {
#ifdef UMBRIEL_HARNESS
    static const bool enabled = [] {
      const char* value = std::getenv("UMBRIEL_HANDOFF_PROBE");
      return value != nullptr && std::string_view(value) == "1";
    }();
    if (enabled) {
      return {0.2F, 1.0F / 3.0F, 0.4F, 1.0F};
    }
#endif
    return fallback;
  }

} // namespace umbriel
