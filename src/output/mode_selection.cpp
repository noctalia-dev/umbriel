#include "output/mode_selection.h"

#include "wlr_color.h"

#include <cmath>
#include <cstdint>
#include <utility>

extern "C" {
#include <wlr/types/wlr_output.h>
}

namespace umbriel {

  bool outputCanAutoEnable(wlr_output* output) {
    if (wl_list_empty(&output->modes)) {
      return true;
    }
    wlr_output_mode* mode = nullptr;
    wl_list_for_each(mode, &output->modes, link) {
      if (mode->preferred) {
        return true;
      }
    }
    const auto populated = [](const char* value) { return value != nullptr && value[0] != '\0'; };
    return populated(output->make) || populated(output->model) || populated(output->serial);
  }

  // Keyword targets rank by the target metric, then the other metric; the preferred mark plays no part.
  static std::pair<int64_t, int64_t> targetRank(OutputModeTarget target, const wlr_output_mode& mode) {
    const int64_t pixels = int64_t{mode.width} * mode.height;
    if (target == OutputModeTarget::HighRefreshRate) {
      return {mode.refresh, pixels};
    }
    return {pixels, mode.refresh};
  }

  wlr_output_mode* selectOutputMode(wlr_output* output, const OutputMode& configured) {
    wlr_output_mode* selected = nullptr;
    wlr_output_mode* mode = nullptr;
    wl_list_for_each(mode, &output->modes, link) {
      if (configured.target != OutputModeTarget::None) {
        if (selected == nullptr || targetRank(configured.target, *mode) > targetRank(configured.target, *selected)) {
          selected = mode;
        }
        continue;
      }

      if (mode->width != configured.width || mode->height != configured.height) {
        continue;
      }
      if (configured.refreshMHz != 0) {
        if (selected == nullptr
            || std::abs(mode->refresh - configured.refreshMHz) < std::abs(selected->refresh - configured.refreshMHz)) {
          selected = mode;
        }
      } else if (
          selected == nullptr
          || (mode->preferred && !selected->preferred)
          || (mode->preferred == selected->preferred && mode->refresh > selected->refresh)
      ) {
        selected = mode;
      }
    }
    return selected;
  }

  wlr_output_mode* loginOutputMode(wlr_output* output) {
    if (output->enabled && output->current_mode != nullptr) {
      wlr_output_mode* mode = nullptr;
      wl_list_for_each(mode, &output->modes, link) {
        if (mode == output->current_mode && mode->width > 0 && mode->height > 0) {
          return mode;
        }
      }
    }
    return wlr_output_preferred_mode(output);
  }

  wlr_output_mode* preferredFallbackMode(wlr_output* output, const wlr_output_mode* staged) {
    wlr_output_mode* preferred = wlr_output_preferred_mode(output);
    return preferred == staged ? nullptr : preferred;
  }

  bool liveModeMatches(const wlr_output& output, const wlr_output_mode* mode) {
    return output.enabled && output.current_mode == mode;
  }

  bool outputEnableNeedsStaging(const wlr_output& output, bool enabled) { return !(enabled && output.enabled); }

  bool colorChangeNeedsModeset(const wlr_output& output, uint32_t renderFormat, bool hdr) {
    return output.render_format != renderFormat || (output.image_description != nullptr) != hdr;
  }

} // namespace umbriel
