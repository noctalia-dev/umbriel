#include "output/output_color.h"

#include "core/log.h"
#include "output/color_manager.h"
#include "output/connector_hdr_state.h"
#include "output/gamma_transition.h"
#include "output/hdr_format.h"
#include "output/mode_selection.h"
#include "output/output_content.h"
#include "output/output_settings.h"
#include "output/render_device.h"
#include "output/sdr_format.h"
#include "scene/desktop_output.h"
#include "scene/surface_colors.h"
#include "view/view.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    // wlroots writes max bpc only in commits that allow a modeset, and the kernel may require one to change
    // colorspace or to switch HDR on or off.
    void allowModesetForColorChange(wlr_output_state& state, const wlr_output& output, uint32_t format, bool hdr) {
      if (colorChangeNeedsModeset(output, format, hdr)) {
        state.allow_reconfiguration = true;
      }
    }
  } // namespace

  OutputColor::OutputColor(
      DesktopOutput& output, const OutputSettings& settings, const OutputContent& content, const OutputBackend& backend
  )
      : m_output(output), m_settings(settings), m_content(content), m_backend(backend),
        m_hdrMetadata(hdrStaticMetadataForOutput(output.wlr())) {}

  bool OutputColor::hdrRequested() const {
    if (View* view = m_content.focused(m_output)) {
      if (const std::optional<HdrMode> mode = view->rules().resolved().hdr) {
        return hdrEnabled(
            *mode, view->role().scheduledFullscreen() || view->role().currentFullscreen(), hdrEligible(view)
        );
      }
    }
    return hdrEnabled(m_settings.hdr(), m_fullscreenHdr, m_autoHdrOwner != nullptr);
  }

  bool OutputColor::hdrActive() const { return m_output.wlr()->image_description != nullptr; }

  bool OutputColor::automaticHdrAvailable() const {
    if (!m_output.wlr()->enabled || !m_output.desktopEnabled() || !m_hdrAvailable) {
      return false;
    }
    HdrMode mode = m_settings.hdr();
    if (View* view = m_content.focused(m_output)) {
      mode = view->rules().resolved().hdr.value_or(mode);
    }
    return mode == HdrMode::Auto;
  }

  bool OutputColor::tenBitActive() const {
    return deriveTenBitSdrActive(m_output.wlr()->enabled, hdrActive(), m_output.wlr()->render_format);
  }

  float OutputColor::sdrWhite() const { return m_runtimeSdrWhite.value_or(m_settings.sdrWhite()); }

  void OutputColor::setRuntimeSdrWhite(float nits) {
    if (m_runtimeSdrWhite && *m_runtimeSdrWhite == nits) {
      return;
    }
    m_runtimeSdrWhite = nits;
    kLog.info("output '{}': live SDR white {} cd/m2", m_output.wlr()->name, nits);
    restoreScene();
    wlr_output_schedule_frame(m_output.wlr());
  }

  wlr_color_transform* OutputColor::sdrTransform(bool hdr) const {
    return sdrGamutStaged(m_panel.transform() != nullptr, m_settings.sdrGamut(), hdr) ? m_panel.transform() : nullptr;
  }

  bool OutputColor::hdrEligible(const View* view) const {
    return view != nullptr
        && OutputContent::shownFullscreen(*view, m_output)
        && m_backend.surfaceColors.hdrDescription(view->role().surface()) != nullptr;
  }

  void OutputColor::chooseHdrOwner() {
    const HdrMode mode = m_settings.hdr();
    m_fullscreenHdr = mode == HdrMode::Fullscreen && m_content.holdsFullscreen(m_output);
    if (mode != HdrMode::Auto) {
      m_autoHdrOwner = nullptr;
    } else if (!hdrEligible(m_autoHdrOwner)) {
      m_autoHdrOwner = m_content.find([this](const View& view) { return hdrEligible(&view); });
    }
  }

  void OutputColor::follow() {
    chooseHdrOwner();
    requestTransition();
  }

  void OutputColor::forget(const View* view) {
    if (m_settings.hdr() == HdrMode::Fullscreen && !m_content.holdsFullscreen(m_output, view)) {
      m_fullscreenHdr = false;
    }
    if (m_autoHdrOwner == view) {
      m_autoHdrOwner = nullptr;
    }
    requestTransition();
  }

  void OutputColor::publishDescriptions() const { m_backend.colorManager.updatePreferredDescriptions(); }

  bool OutputColor::transitionPending() const {
    return m_hdrTransition.pending(m_output.wlr()->enabled, hdrRequested());
  }

  void OutputColor::requestTransition() {
    if (transitionPending()) {
      m_output.scheduleFullFrame();
    }
    publishDescriptions();
  }

  void OutputColor::modeChanged() {
    // Mode changes can drop the DRM gamma LUT; re-apply on the next frame.
    m_gammaDirty = true;
    probeHdr();
    publishDescriptions();
  }

  void OutputColor::customModeChanged() {
    m_panel.update(m_output.wlr(), m_settings.rule(), *m_backend.device.renderer(), true);
    modeChanged();
  }

  void OutputColor::gammaChanged(wlr_gamma_control_v1* control) {
    syncHdrWhitePoint(control);
    if (hdrActive()) {
      // The scene applies the requested white point before PQ encoding.
      // Keep the full table for SDR instead of applying it to PQ values.
      m_gammaDirty = false;
      return;
    }
    m_gammaDirty = true;
    wlr_output_schedule_frame(m_output.wlr());
  }

  void OutputColor::syncScene() {
    wlr_scene_output_set_sdr_white_level(m_output.sceneOutput(), hdrActive() ? sdrWhite() : 0.0F);
    syncHdrWhitePoint(wlr_gamma_control_manager_v1_get_control(m_backend.gamma, m_output.wlr()));
  }

  void OutputColor::syncHdrWhitePoint(wlr_gamma_control_v1* control) {
    const auto white = hdrWhitePointFromGamma(
        control != nullptr ? control->table : nullptr, control != nullptr ? control->ramp_size : 0
    );
    wlr_scene_output_set_hdr_white_point(m_output.sceneOutput(), white.data());
  }

  bool OutputColor::prepare() {
    // Never force from the routine re-apply path: the profile's key carries the file's mtime and the EDID fingerprint,
    // so only real changes re-read and rebuild. Force stays reserved for the mode-change path.
    if (m_panel.update(m_output.wlr(), m_settings.rule(), *m_backend.device.renderer(), false)) {
      publishDescriptions();
    }
    const auto transfer = m_settings.sdrTransfer() == SdrTransfer::Srgb ? WLR_COLOR_TRANSFER_FUNCTION_SRGB
                                                                        : WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
    if (!wlr_scene_output_set_sdr_transfer_function(m_output.sceneOutput(), transfer)) {
      kLog.error("output '{}': failed to apply SDR transfer function", m_output.wlr()->name);
      return false;
    }
    return true;
  }

  OutputColor::Request OutputColor::request(wlr_output_state& state, bool enabled) const {
    const wlr_output& live = *m_output.wlr();
    Request request;
    request.hdr = hdrRequested();
    request.wasHdr = hdrActive() || m_backend.connectorHdr.mayHoldHdr(live.backend, live.name);
    if (!enabled || !request.hdr) {
      return request;
    }
    if ((live.supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0) {
      request.failure = "display does not advertise PQ";
    } else if ((live.supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0) {
      request.failure = "display does not advertise BT.2020 primaries";
    } else if (!m_backend.device.renderer()->features.output_color_transform) {
      request.failure = "renderer lacks FP16 output transform";
    } else {
      request.description = makeHdrOutputDescription(live.default_primaries, m_hdrMetadata);
      request.describable = wlr_output_state_set_image_description(&state, &request.description);
      if (!request.describable) {
        request.failure = "failed to stage HDR image description";
      }
    }
    return request;
  }

  void OutputColor::stageHdr(wlr_output_state& state, uint32_t format, const Request& request) const {
    wlr_output_state_set_color_transform(&state, nullptr);
    wlr_output_state_set_image_description(&state, &request.description);
    wlr_output_state_set_render_format(&state, format);
    allowModesetForColorChange(state, *m_output.wlr(), format, true);
  }

  void OutputColor::stageSdr(wlr_output_state& state, uint32_t format) const {
    const GammaTransitionOps gamma{
        .clear = [&] { wlr_output_state_set_color_transform(&state, nullptr); },
        .apply =
            [&] {
              wlr_gamma_control_v1* control = wlr_gamma_control_manager_v1_get_control(m_backend.gamma, m_output.wlr());
              if (wlr_gamma_control_v1_apply(control, &state)) {
                return true;
              }
              if (control != nullptr) {
                wlr_gamma_control_v1_send_failed_and_destroy(control);
              }
              return false;
            },
    };
    (void)stageGammaForOutputMode(GammaOutputMode::Sdr, gamma);
    wlr_output_state_set_render_format(&state, format);
    allowModesetForColorChange(state, *m_output.wlr(), format, false);
  }

  void OutputColor::composeFor(bool hdr) {
    wlr_scene_output_set_sdr_white_level(m_output.sceneOutput(), hdr ? sdrWhite() : 0.0F);
  }

  void OutputColor::restoreScene() {
    syncScene();
    m_output.markBlurBackgroundDirty();
    publishDescriptions();
  }

  void OutputColor::recordCommit(const Request& request, const Outcome& outcome, bool committed) {
    m_hdrTransition.recordCommit(outcome.enabled, request.hdr, committed);
    if (committed) {
      m_backend.connectorHdr.recordCommit(
          m_output.wlr()->backend, m_output.wlr()->name, outcome.imageDescriptionCommitted, hdrActive()
      );
    }
    if (outcome.hdrRejected) {
      m_hdrAvailable = false;
    }
  }

  void OutputColor::report(const Request& request, const Outcome& outcome) {
    if (outcome.enabled) {
      // Every successful enabled-state commit staged either an HDR bypass or the latest SDR gamma table.
      m_gammaDirty = false;
    }
    if (hdrActive()) {
      m_hdrAvailable = true;
      setHdrFallbackReason({});
    } else if (!request.hdr) {
      setHdrFallbackReason({});
    } else if (outcome.enabled) {
      if (!outcome.hdrFailure.empty()) {
        m_hdrAvailable = false;
      }
      setHdrFallbackReason(outcome.hdrFailure);
    }
    const bool lacksTenBit = outcome.enabled && !tenBitActive() && !hdrActive() && m_settings.bitDepth() == 10;
    setBitDepthFallbackReason(lacksTenBit ? outcome.tenBitFailure : std::string_view{});
    syncScene();
  }

  void OutputColor::probeHdr(bool activationRejected) {
    wlr_output& live = *m_output.wlr();
    wlr_renderer* renderer = m_backend.device.renderer();
    m_hdrAvailable = false;
    if (!live.enabled
        || !m_output.desktopEnabled()
        || (live.supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0
        || (live.supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0
        || !renderer->features.output_color_transform) {
      return;
    }
    if (hdrActive()) {
      m_hdrAvailable = true;
      return;
    }
    // A successful SDR fallback after a rejected HDR request is not evidence
    // that HDR became available. A later configuration retry can probe again.
    if (activationRejected) {
      return;
    }
    const wlr_drm_format_set* formats =
        wlr_output_get_primary_formats(&live, m_backend.device.allocator()->buffer_caps);
    wlr_output_state state{};
    wlr_output_state_init(&state);
    state.allow_reconfiguration = true;
    wlr_output_state_set_color_transform(&state, nullptr);
    const auto description = makeHdrOutputDescription(live.default_primaries, m_hdrMetadata);
    if (wlr_output_state_set_image_description(&state, &description)) {
      m_hdrAvailable =
          selectHdrRenderFormat(live.render_format, [&](uint32_t format) {
            if (formats != nullptr && wlr_drm_format_set_get(formats, format) == nullptr) {
              return false;
            }
            wlr_output_state_set_render_format(&state, format);
            if (wlr_output_test_state(&live, &state)) {
              return true;
            }
            // The real activation path can drop VRR when HDR needs it disabled.
            if (live.adaptive_sync_supported && live.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) {
              wlr_output_state_set_adaptive_sync_enabled(&state, false);
              return wlr_output_test_state(&live, &state);
            }
            return false;
          }).has_value();
    }
    wlr_output_state_finish(&state);
    if (m_hdrAvailable && hdrRequested()) {
      // A mode change can make a previously rejected request usable. Retry at
      // the frame boundary instead of treating its old SDR fallback as final.
      m_hdrTransition.recordCommit(true, false, true);
      m_output.scheduleFullFrame();
    }
  }

  bool OutputColor::stageGamma(wlr_output_state& state) {
    // Hardware gamma only (DRM). Nested Wayland has no gamma LUT; leave that alone.
    if (hdrActive() || wlr_output_get_gamma_size(m_output.wlr()) == 0) {
      m_gammaDirty = false;
      return false;
    }
    wlr_gamma_control_v1* control = wlr_gamma_control_manager_v1_get_control(m_backend.gamma, m_output.wlr());
    if (wlr_gamma_control_v1_apply(control, &state)) {
      return true;
    }
    if (control != nullptr) {
      wlr_gamma_control_v1_send_failed_and_destroy(control);
    }
    m_gammaDirty = false;
    return false;
  }

  void OutputColor::setHdrFallbackReason(std::string_view reason) {
    if (m_hdrFallbackReason == reason) {
      return;
    }
    m_hdrFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': HDR unavailable: {}", m_output.wlr()->name, reason);
    }
  }

  void OutputColor::setBitDepthFallbackReason(std::string_view reason) {
    if (m_bitDepthFallbackReason == reason) {
      return;
    }
    m_bitDepthFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': 10-bit SDR unavailable: {}", m_output.wlr()->name, reason);
    }
  }

} // namespace umbriel
