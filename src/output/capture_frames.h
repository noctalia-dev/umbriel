#pragma once

struct wlr_scene_output_state_options;

namespace umbriel {

  class DesktopOutput;
  class EffectRegistry;
  class OutputZoom;

  // Frames that a screen capture reads: kept composited, converted to SDR, and without the effects and windows it must
  // not see. Also keeps an animating output composited.
  class CaptureFrames {
  public:
    CaptureFrames(const DesktopOutput& output, const EffectRegistry& effects, const OutputZoom& zoom)
        : m_output(output), m_effects(effects), m_zoom(zoom) {}
    ~CaptureFrames();

    CaptureFrames(const CaptureFrames&) = delete;
    CaptureFrames& operator=(const CaptureFrames&) = delete;

    void setAnimating(bool animating);
    // Whether anything but this output's own animations holds a render lock.
    bool active() const { return renderLocks() > 0; }
    void stage(wlr_scene_output_state_options& options, bool hdr);
    // The last built frame kept something out of a capture, so the screen still shows it that way.
    bool excluded() const { return m_excluded; }
    // Asks for the frame that puts it back, once no capture needs it out.
    void releaseUnused() const;
    // Same, when a capture ended whose render lock is still held.
    void captureEnded() const;

  private:
    int renderLocks() const;
    bool effectsExcluded() const;
    bool windowsExcluded() const;

    const DesktopOutput& m_output;
    const EffectRegistry& m_effects;
    const OutputZoom& m_zoom;
    bool m_animating = false;
    bool m_excluded = false;
  };

} // namespace umbriel
