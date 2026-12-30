#pragma once

#include "output/hdr_metadata.h"
#include "output/hdr_transition.h"
#include "output/output_backend.h"
#include "output/panel_profile.h"

#include <optional>
#include <string>
#include <string_view>

struct wlr_color_transform;
struct wlr_gamma_control_v1;
struct wlr_output_state;

namespace umbriel {

  class DesktopOutput;
  class OutputContent;
  class OutputSettings;
  class View;

  // The color one output is driven in: HDR or SDR and its fallbacks, the panel's characterization, the live SDR white
  // level and the gamma table.
  class OutputColor {
  public:
    // The HDR side of one configured commit.
    struct Request {
      bool hdr = false;         // policy asks for HDR
      bool wasHdr = false;      // the connector is, or was left, in HDR
      bool describable = false; // the HDR image description could be staged
      std::string_view failure; // why HDR cannot even be tried
      wlr_output_image_description description{};
    };
    // How a configured commit went.
    struct Outcome {
      bool enabled = false;
      bool imageDescriptionCommitted = false;
      bool hdrRejected = false;
      std::string_view hdrFailure;
      std::string_view tenBitFailure;
    };

    OutputColor(
        DesktopOutput& output, const OutputSettings& settings, const OutputContent& content,
        const OutputBackend& backend
    );

    OutputColor(const OutputColor&) = delete;
    OutputColor& operator=(const OutputColor&) = delete;

    bool hdrRequested() const;
    bool hdrActive() const;
    // Whether the output would switch to HDR for a client that presents it.
    bool automaticHdrAvailable() const;
    bool tenBitActive() const;
    const std::string& hdrFallbackReason() const { return m_hdrFallbackReason; }
    const std::string& bitDepthFallbackReason() const { return m_bitDepthFallbackReason; }

    float sdrWhite() const;
    std::optional<float> runtimeSdrWhite() const { return m_runtimeSdrWhite; }
    // Overrides the configured level until the output is configured again.
    void setRuntimeSdrWhite(float nits);
    void resetRuntimeSdrWhite(std::optional<float> nits) { m_runtimeSdrWhite = nits; }

    const PanelProfile& panel() const { return m_panel; }
    // The transform frames must carry while SDR gamut mapping is staged, or null. An active HDR image description owns
    // the output transform instead (the scene asserts the two are never combined).
    wlr_color_transform* sdrTransform() const { return sdrTransform(hdrActive()); }
    wlr_color_transform* sdrTransform(bool hdr) const;
    bool sdrCalibrated() const { return m_panel.calibrated() && sdrTransform() != nullptr; }

    // Re-evaluates automatic HDR after surface color, fullscreen, visibility, or output membership changes. The switch
    // rides the next frame.
    void follow();
    void forget(const View* view);
    // Picks the window automatic HDR follows for the current policy.
    void chooseHdrOwner();
    // Tells clients about every output and preferred description that changed.
    void publishDescriptions() const;
    // Whether the committed HDR state no longer matches the policy.
    bool transitionPending() const;

    // The mode or enabled state changed outside a configured commit.
    void modeChanged();
    // Like modeChanged, and rebuilds the SDR transform from the current characterization.
    void customModeChanged();
    void gammaChanged(wlr_gamma_control_v1* control);
    // The table must be uploaded again: powering an output off drops it.
    void reloadGamma() { m_gammaDirty = true; }
    // Aligns the scene with the live output.
    void syncScene();

    // The steps of a configured commit, in order. Prepares what frames are composed in; false when it cannot.
    [[nodiscard]] bool prepare();
    [[nodiscard]] Request request(wlr_output_state& state, bool enabled) const;
    void stageHdr(wlr_output_state& state, uint32_t format, const Request& request) const;
    void stageSdr(wlr_output_state& state, uint32_t format) const;
    // Composes the next frame for the target encoding, ahead of its commit.
    void composeFor(bool hdr);
    // A commit that did not go through may have prepared the scene for the requested encoding.
    void restoreScene();
    void recordCommit(const Request& request, const Outcome& outcome, bool committed);
    // Tells what the commit left active and why the rest is not.
    void report(const Request& request, const Outcome& outcome);
    void probeHdr(bool activationRejected = false);

    // The gamma table of an ordinary frame. Uploading it stalls the display, so it is staged only after a change.
    bool gammaPending() const { return m_gammaDirty; }
    // Returns whether `state` now carries the table; gammaUploaded() follows when it commits.
    [[nodiscard]] bool stageGamma(wlr_output_state& state);
    void gammaUploaded() { m_gammaDirty = false; }

  private:
    bool hdrEligible(const View* view) const;
    void requestTransition();
    void setHdrFallbackReason(std::string_view reason);
    void setBitDepthFallbackReason(std::string_view reason);
    void syncHdrWhitePoint(wlr_gamma_control_v1* control);

    DesktopOutput& m_output;
    const OutputSettings& m_settings;
    const OutputContent& m_content;
    OutputBackend m_backend;
    std::optional<HdrStaticMetadata> m_hdrMetadata;
    std::optional<float> m_runtimeSdrWhite;
    PanelProfile m_panel;
    HdrTransition m_hdrTransition;
    // Retain an activation rejection until an explicit output reconfiguration
    // probes support again. Ordinary SDR frames must not re-advertise it.
    bool m_hdrAvailable = false;
    bool m_fullscreenHdr = false;   // a fullscreen window asks for HDR under HdrMode::Fullscreen
    View* m_autoHdrOwner = nullptr; // the window HdrMode::Auto follows
    bool m_gammaDirty = false;
    std::string m_hdrFallbackReason;
    std::string m_bitDepthFallbackReason;
  };

} // namespace umbriel
