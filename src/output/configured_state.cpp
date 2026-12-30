#include "output/configured_state.h"

#include "core/log.h"
#include "output/format_sequence.h"
#include "output/mode_selection.h"
#include "output/presentation_policy.h"
#include "output/render_device.h"
#include "scene/desktop_output.h"
#include "wlr.h"

#include <drm_fourcc.h>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    const char* tenBitFormatName(uint32_t format) { return format == DRM_FORMAT_XRGB2101010 ? "XR30" : "XB30"; }
  } // namespace

  ConfiguredState::ConfiguredState(
      DesktopOutput& output, OutputSettings& settings, OutputColor& color, PresentationPolicy& presentation,
      const RenderDevice& device, CommitFrame commitFrame
  )
      : m_output(output), m_settings(settings), m_color(color), m_presentation(presentation), m_device(device),
        m_commitFrame(std::move(commitFrame)) {}

  ConfiguredState::Staged ConfiguredState::stage(wlr_output_state& state, bool stageGeometry) {
    const wlr_output& live = *m_output.wlr();
    Staged staged{.enabled = m_output.desktopEnabled() && !m_output.dpmsOff(), .stageGeometry = stageGeometry};
    if (stageGeometry && outputEnableNeedsStaging(live, staged.enabled)) {
      wlr_output_state_set_enabled(&state, staged.enabled);
    }
    if (staged.enabled && stageGeometry) {
      staged.geometry = m_settings.stage(state);
    }
    // A preview or rollback must finish before the IPC reply releases the snapshot. Without geometry, image-description
    // and max-bpc changes may still require a modeset even though the live mode stays unchanged.
    if (stageGeometry ? m_settings.previewing() : staged.enabled) {
      state.allow_reconfiguration = true;
    }

    // Try with VRR first (if requested and supported), then without.
    staged.vrrWanted = staged.enabled && m_presentation.vrrWanted();
    if (staged.vrrWanted && !live.adaptive_sync_supported) {
      kLog.warn("output '{}': VRR requested but adaptive sync is not supported", live.name);
    }
    m_presentation.retryVrr();
    // An HDR transition modesets, so it could switch VRR on where a frame commit cannot; if the driver then rejects
    // switching it off again, VRR stays on after the fullscreen content that wanted it is gone. Leave enabling to the
    // frame path, which tests the change and remembers a rejection.
    staged.tryVrr = staged.vrrWanted && live.adaptive_sync_supported && (stageGeometry || m_presentation.vrrActive());

    staged.color = m_color.request(state, staged.enabled);
    return staged;
  }

  ConfiguredState::Result ConfiguredState::apply(bool stageGeometry) {
    if (!m_color.prepare()) {
      return Result::Failed;
    }
    const char* name = m_output.wlr()->name;
    wlr_output_state state{};
    wlr_output_state_init(&state);
    const Staged staged = stage(state, stageGeometry);

    FormatSequenceResult sequence;
    bool deferred = false;
    if (staged.enabled) {
      sequence = commitFormats(state, staged, deferred);
      logSequence(staged, sequence);
      m_modeFallbackWarned = m_modeFallbackWarned || sequence.modeFallbackWarnedNow;
      if (sequence.committed) {
        m_vrrDroppedTier = sequence.vrrDropped ? std::optional(sequence.committedTier) : std::nullopt;
      }
    } else {
      sequence.committed = wlr_output_commit_state(m_output.wlr(), &state);
    }
    const OutputColor::Outcome outcome{
        .enabled = staged.enabled,
        .imageDescriptionCommitted = (state.committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) != 0,
        .hdrRejected = staged.color.hdr && !sequence.retry && !sequence.hdrFail.empty(),
        .hdrFailure = sequence.hdrFail,
        .tenBitFailure = sequence.sdr10Fail,
    };
    wlr_output_state_finish(&state);

    if (deferred) {
      m_retry.defer(stageGeometry);
      m_color.restoreScene();
      kLog.info("output '{}': page flip pending, deferring configured state to the next frame", name);
      m_output.scheduleFullFrame();
      return Result::Deferred;
    }
    m_retry.reset();
    m_color.recordCommit(staged.color, outcome, sequence.committed);
    if (!sequence.committed) {
      m_color.restoreScene();
      kLog.error("output '{}': failed to commit configured state", name);
      return Result::Failed;
    }
    // A preview offers exactly the mode it names.
    if (stageGeometry && m_settings.previewing() && m_settings.rollback() == nullptr && sequence.usedModeFallback) {
      return Result::Failed;
    }
    if (stageGeometry && !sequence.usedModeFallback) {
      m_modeFallbackWarned = false;
    }
    m_settings.adopted(staged.geometry);
    m_color.report(staged.color, outcome);
    logApplied(staged.enabled);
    if (stageGeometry) {
      m_color.probeHdr(outcome.hdrRejected);
    }
    if (staged.vrrWanted && !staged.tryVrr) {
      m_presentation.followVrr();
    }
    m_color.publishDescriptions();
    return Result::Committed;
  }

  FormatSequenceResult ConfiguredState::commitFormats(wlr_output_state& state, const Staged& staged, bool& deferred) {
    wlr_output& live = *m_output.wlr();
    const wlr_drm_format_set* primaryFormats = wlr_output_get_primary_formats(&live, m_device.allocator()->buffer_caps);
    const auto isPrimaryFormat = [primaryFormats](uint32_t format) {
      return primaryFormats == nullptr || wlr_drm_format_set_get(primaryFormats, format) != nullptr;
    };
    const auto stageVrr = [&](bool vrr) {
      if (live.adaptive_sync_supported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, vrr);
      }
    };
    wlr_output_mode* keptLiveMode = staged.geometry.keptLiveMode;

    const FormatSequenceParams params{
        .hdrRequested = staged.color.hdr,
        .imageDescAvailable = staged.color.describable,
        .hdrWasActive = staged.color.wasHdr,
        .currentRenderFormat = live.render_format,
        .bitDepth = m_settings.bitDepth(),
        .tryVrrOn = staged.tryVrr,
        .configuredModeSpec = staged.geometry.spec ? &*staged.geometry.spec : nullptr,
        .preferredMode = staged.stageGeometry ? preferredFallbackMode(&live, staged.geometry.stagedMode) : nullptr,
        .keptLiveMode = keptLiveMode,
        .modeFallbackAlreadyWarned = m_modeFallbackWarned,
        .vrrDroppedTier = m_vrrDroppedTier,
        .earlyHdrFail = staged.color.failure,
    };
    const FormatSequenceOps ops{
        .stageSdr =
            [&](uint32_t format, bool vrr) {
              if (format != DRM_FORMAT_XRGB8888 && !isPrimaryFormat(format)) {
                return false;
              }
              stageVrr(vrr);
              m_color.stageSdr(state, format);
              return true;
            },
        .stageHdr =
            [&](uint32_t format, bool vrr) {
              if (!isPrimaryFormat(format)) {
                return false;
              }
              stageVrr(vrr);
              m_color.stageHdr(state, format, staged.color);
              return true;
            },
        .test =
            [&] {
              // A kept live mode leaves wlroots nothing to change, so it skips the KMS test unless a buffer is sent.
              if (keptLiveMode != nullptr && !wlr_output_configure_primary_swapchain(&live, &state, &live.swapchain)) {
                return false;
              }
              return wlr_output_test_state(&live, &state);
            },
        .commit = [&] { return commit(state, staged.stageGeometry, deferred); },
        .clearImageDescription = [&] { wlr_output_state_set_image_description(&state, nullptr); },
        .stageMode = [&](wlr_output_mode* mode) { wlr_output_state_set_mode(&state, mode); },
        .warnModeFallback =
            [&](std::string_view requested, const wlr_output_mode& fallback) {
              kLog.warn(
                  "output '{}': configured mode {} could not be applied, using preferred mode "
                  "{}x{}@{}mHz",
                  live.name, requested, fallback.width, fallback.height, fallback.refresh
              );
            },
        .warnVrrDropped =
            [&](FormatTier tier) {
              switch (tier) {
              case FormatTier::Hdr:
                kLog.warn("output '{}': HDR is incompatible with VRR, keeping VRR disabled", live.name);
                break;
              case FormatTier::Sdr10:
                kLog.warn("output '{}': 10-bit SDR is incompatible with VRR, keeping VRR disabled", live.name);
                break;
              case FormatTier::Sdr8:
                kLog.warn(
                    "output '{}': configured state commit failed with VRR enabled, keeping VRR disabled", live.name
                );
                break;
              }
            },
    };
    return runFormatSequence(params, ops);
  }

  FormatCommitResult ConfiguredState::commit(const wlr_output_state& state, bool stageGeometry, bool& deferred) {
    switch (m_commitFrame(state, stageGeometry)) {
    case RenderedStateCommitResult::Committed:
      return FormatCommitResult::Committed;
    case RenderedStateCommitResult::CommitFailed:
      // wlroots refuses a non-blocking commit while the previous page flip is pending. That is transient, so
      // retry at the next frame boundary; a commit that fails again there takes the normal fallbacks.
      if (m_output.wlr()->enabled && m_retry.shouldDefer(m_output.wlr()->frame_pending, state.allow_reconfiguration)) {
        deferred = true;
        return FormatCommitResult::Retry;
      }
      return FormatCommitResult::Rejected;
    case RenderedStateCommitResult::BuildFailed:
    case RenderedStateCommitResult::MissingBuffer:
      return FormatCommitResult::Retry;
    }
    std::unreachable();
  }

  void ConfiguredState::logSequence(const Staged& staged, const FormatSequenceResult& sequence) const {
    const char* name = m_output.wlr()->name;
    if (sequence.usedLiveModeRetry) {
      const wlr_output_mode& kept = *staged.geometry.keptLiveMode;
      kLog.info(
          "output '{}': backend rejected keeping live mode {}x{}@{}mHz, retried with a modeset", name, kept.width,
          kept.height, kept.refresh
      );
    }
    if (!sequence.committed) {
      return;
    }
    if (sequence.committedTier == FormatTier::Hdr) {
      kLog.info("output '{}': selected HDR render format {}", name, tenBitFormatName(sequence.committedFormat));
    } else if (sequence.committedTier == FormatTier::Sdr10) {
      kLog.info("output '{}': selected 10-bit SDR render format {}", name, tenBitFormatName(sequence.committedFormat));
    }
  }

  void ConfiguredState::logApplied(bool enabled) const {
    wlr_output& live = *m_output.wlr();
    if (enabled) {
      kLog.info(
          "output '{}': applied mode={}x{}@{}mHz scale={} transform={}", live.name, live.width, live.height,
          live.refresh, live.scale, static_cast<int>(live.transform)
      );
    } else if (m_output.desktopEnabled()) {
      kLog.info("output '{}': powered off", live.name);
    } else if (m_settings.rule() == nullptr && !outputCanAutoEnable(&live)) {
      kLog.info(
          "output '{}': not enabled automatically because it has no preferred mode or display identity", live.name
      );
    } else {
      kLog.info("output '{}': disabled by {}", live.name, m_settings.enabled() ? "output management" : "config");
    }
  }

} // namespace umbriel
