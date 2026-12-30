#pragma once

#include "scene/effect_audio.h"
#include "scene/effect_cadence.h"
#include "scene/effect_selection.h"
#include "scene/live_effect_uniforms.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class AnimationClock;
  class DesktopOutput;
  class EffectRegistry;
  class SessionState;

  // One output's persistent effects: the screen preset and its slot, the session's cursor preset as drawn here, the
  // inputs latched for both, and when they draw.
  class OutputEffects {
  public:
    // What one frame does for effects.
    struct Frame {
      // It advances them, within effects.max_fps.
      bool advances = false;
      // It draws them at a new time.
      bool stamped = false;
    };

    OutputEffects(
        DesktopOutput& output, EffectRegistry& registry, const AnimationClock& clock, const SessionState& session
    );

    OutputEffects(const OutputEffects&) = delete;
    OutputEffects& operator=(const OutputEffects&) = delete;

    EffectSlot& screenSlot() { return m_screenSlot; }
    const EffectSlot& screenSlot() const { return m_screenSlot; }
    // Seconds persistent effects on this output draw at. Advances on effect frames, follows the clock while nothing
    // here needs them, and holds the frozen instant while the clock is frozen.
    float seconds() const { return m_seconds; }
    // Frames that reached the screen with effects advanced. A frame whose build or commit failed drew nothing.
    uint64_t framesDrawn() const { return m_framesDrawn; }
    // Effect instances on this output that need frames of their own.
    unsigned eligible() const;

    // Asks for a frame on behalf of persistent effects.
    void requestFrame();
    void audioChanged();
    void liveUniformsChanged();
    // Pushes the effect capture policy and the screen and cursor presets to this output's scene. Detached while
    // effects are suspended; the instances are visible only while the output is enabled.
    void apply();

    // The steps of one frame, in order. Between the first and the last, requestFrame does nothing: endFrame decides.
    void enterFrame() { m_inFrame = true; }
    [[nodiscard]] Frame beginFrame(uint64_t nowMsec);
    // Rebinds the presets with the inputs of this frame, once the animation clock has ticked.
    void refresh(const Frame& frame);
    void drawn(const Frame& frame);
    // Arms the next effect frame. A failed frame leaves pacing to its retry.
    void endFrame(uint64_t nowMsec, bool failed);

  private:
    bool audioPending() const;
    bool liveUniformsPending() const;
    bool needsFrames() const;

    DesktopOutput& m_output;
    EffectRegistry& m_registry;
    const AnimationClock& m_clock;
    const SessionState& m_session;
    EffectCadence m_cadence;
    EffectSlot m_screenSlot;
    EffectAudio m_audio{};                            // bands and availability latched at the last effect frame
    std::optional<LiveEffectUniforms> m_liveUniforms; // values latched for the selected screen program
    float m_seconds = 0.0F;
    uint64_t m_framesDrawn = 0;
    bool m_timed = false; // a visible screen or cursor instance here reads umbriel_time
    bool m_inFrame = false;
    char m_cursorOwner{}; // ledger identity of the cursor slot; the screen slot uses `this`
  };

} // namespace umbriel
