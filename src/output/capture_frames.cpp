#include "output/capture_frames.h"

#include "config/config.h"
#include "output/output_zoom.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "wlr.h"

namespace umbriel {

  CaptureFrames::~CaptureFrames() { setAnimating(false); }

  void CaptureFrames::setAnimating(bool animating) {
    if (animating != m_animating) {
      wlr_output_lock_attach_render(m_output.wlr(), animating);
      m_animating = animating;
    }
  }

  int CaptureFrames::renderLocks() const { return m_output.wlr()->attach_render_locks - (m_animating ? 1 : 0); }

  bool CaptureFrames::effectsExcluded() const {
    // Keyed on configuration, not instances: a close snapshot keeps its window slots after its instances leave.
    return active() && !config().effects.inCapture && (m_effects.inPlaceReferenced() || m_zoom.zoomed());
  }

  bool CaptureFrames::windowsExcluded() const {
    return active() && umbrielfx_scene_has_capture_exclusion(m_output.sceneOutput()->scene);
  }

  void CaptureFrames::stage(wlr_scene_output_state_options& options, bool hdr) {
    options.capture_sdr = hdr && active();
    options.effect_capture_pending = effectsExcluded();
    options.capture_exclusion = windowsExcluded();
    m_excluded = options.effect_capture_pending || options.capture_exclusion;
  }

  void CaptureFrames::captureEnded() const {
    if (m_excluded && m_output.framesAllowed()) {
      wlr_output_schedule_frame(m_output.wlr());
    }
  }

  void CaptureFrames::releaseUnused() const {
    if (m_excluded && !effectsExcluded() && !windowsExcluded()) {
      captureEnded();
    }
  }

} // namespace umbriel
