#pragma once

#include <cstdint>
#include <drm_fourcc.h>
#include <functional>
#include <optional>
#include <string_view>

struct wlr_output_mode;

namespace umbriel {
  struct OutputMode;

  enum class FormatTier : uint8_t {
    Hdr,
    Sdr10,
    Sdr8,
  };

  enum class FormatCommitResult : uint8_t {
    Committed,
    // The backend refused the commit: try the next format, VRR, or mode fallback.
    Rejected,
    // Preparation failed after an accepted pretest. That proves nothing about the format, so stop the sequence
    // without fallbacks and keep the request pending. Pinned by output-format-sequence.
    Retry,
  };

  struct FormatSequenceParams {
    bool hdrRequested;
    bool imageDescAvailable;
    bool hdrWasActive;
    uint32_t currentRenderFormat;
    int bitDepth;
    bool tryVrrOn;
    const OutputMode* configuredModeSpec; // nullptr = No mode configured
    wlr_output_mode* preferredMode;       // nullptr = No fallback available
    wlr_output_mode* keptLiveMode;        // nullptr = No live mode was kept
    bool modeFallbackAlreadyWarned;
    std::optional<FormatTier> vrrDroppedTier;
    std::string_view earlyHdrFail;
    uint32_t sdr8Format = DRM_FORMAT_XRGB8888;
  };

  struct FormatSequenceOps {
    std::function<bool(uint32_t format, bool vrr)> stageSdr;
    std::function<bool(uint32_t format, bool vrr)> stageHdr;
    std::function<bool()> test;
    std::function<FormatCommitResult()> commit;
    std::function<void()> clearImageDescription;
    std::function<void(wlr_output_mode*)> stageMode;
    std::function<void(std::string_view requested, const wlr_output_mode& fallback)> warnModeFallback;
    std::function<void(FormatTier tier)> warnVrrDropped;
  };

  struct [[nodiscard]] FormatSequenceResult {
    bool committed = false;
    bool usedLiveModeRetry = false;
    bool usedModeFallback = false;
    bool modeFallbackWarnedNow = false;
    bool retry = false;
    FormatTier committedTier = FormatTier::Sdr8;
    uint32_t committedFormat = 0;
    bool vrrDropped = false;
    std::string_view hdrFail;
    std::string_view sdr10Fail;
  };

  FormatSequenceResult runFormatSequence(const FormatSequenceParams& params, const FormatSequenceOps& ops);
} // namespace umbriel
