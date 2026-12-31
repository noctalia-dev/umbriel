#include "scene/output_effects.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/session_state.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "wlr.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <cmath>
#include <ctime>

namespace umbriel {

  namespace {
    uint64_t monotonicMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }

    // Only inputs read by this screen program can cause damage. An empty but
    // present snapshot still matters to a shader reading feed availability.
    std::optional<LiveEffectUniforms>
    screenLiveUniforms(const LiveEffectUniforms* live, const fx_effect_shader* screen) {
      if (live == nullptr || screen == nullptr) {
        return std::nullopt;
      }
      LiveEffectUniforms result{.output = live->output};
      for (size_t i = 0; i < live->count; ++i) {
        if (fx_effect_shader_reads(screen, live->uniforms[i].name)) {
          result.uniforms[result.count++] = live->uniforms[i];
        }
      }
      if (result.count == 0 && !fx_effect_shader_reads(screen, "umbriel_live_available")) {
        return std::nullopt;
      }
      return result;
    }

    // Fills the ring's uniforms and returns the radius it draws within.
    int fillDwellUniforms(fx_animation_parameters& parameters, const DwellVisualState& dwell) {
      const InputConfig& input = config().input;
      const auto cursorSize = static_cast<float>(input.cursor.size);
      const float radius = std::max(cursorSize * 0.75F, 4.0F);
      const float width = std::clamp(cursorSize / 6.0F, 1.0F, radius);
      if (fx_uniform* color = fx_parameters_add_uniform(&parameters, "color", FX_UNIFORM_VEC4, 1)) {
        const std::array<float, 4>& rgba = input.dwellClick.color;
        const float alpha = rgba[3];
        color->floats[0] = rgba[0] * alpha;
        color->floats[1] = rgba[1] * alpha;
        color->floats[2] = rgba[2] * alpha;
        color->floats[3] = alpha;
      }
      const auto add = [&parameters](const char* name, float value) {
        if (fx_uniform* uniform = fx_parameters_add_uniform(&parameters, name, FX_UNIFORM_FLOAT, 1)) {
          uniform->floats[0] = value;
        }
      };
      add("dwell_progress", dwell.dwellProgress);
      add("clicked_progress", dwell.clickedProgress);
      add("stroke_width", width);
      add("outer_radius", radius);
      return static_cast<int>(std::ceil(radius)) + 2;
    }
  } // namespace

  OutputEffects::OutputEffects(
      DesktopOutput& output, EffectRegistry& registry, const AnimationClock& clock, const SessionState& session
  )
      : m_output(output), m_registry(registry), m_clock(clock), m_session(session), m_cadence(output.wlr()) {}

  unsigned OutputEffects::eligible() const { return m_registry.ledger().eligible(&m_output, m_session.hidden()); }

  void OutputEffects::requestFrame() {
    if (m_inFrame) {
      return; // endFrame arms the next effect frame
    }
    m_cadence.request();
  }

  void OutputEffects::audioChanged() {
    if (m_session.hidden() || !m_output.framesAllowed()) {
      m_audio = {};
      wlr_scene_output_set_effect_audio(m_output.sceneOutput(), m_audio.data());
      return;
    }
    if (wlr_scene_output_audio_active(m_output.sceneOutput())) {
      m_cadence.arm(monotonicMsec());
    }
  }

  void OutputEffects::liveUniformsChanged() {
    if (m_output.framesAllowed() && liveUniformsPending()) {
      m_cadence.arm(monotonicMsec());
    }
  }

  bool OutputEffects::audioPending() const {
    return m_audio != m_registry.audio() && wlr_scene_output_audio_active(m_output.sceneOutput());
  }

  bool OutputEffects::liveUniformsPending() const {
    if (!m_output.wlr()->enabled || m_session.hidden()) {
      return false;
    }
    const LiveEffectUniforms* live = m_registry.liveUniforms(m_output);
    if (live == nullptr) {
      return m_liveUniforms.has_value();
    }
    const auto* screen =
        m_registry.ledger().suspended() ? nullptr : m_registry.preset(m_screenSlot.effectiveName(), EffectKind::Screen);
    return screenLiveUniforms(live, screen) != m_liveUniforms;
  }

  // Persistent effects reading time keep an output drawing on their own timer, never through the animation registry:
  // settle, tearing, and the render lock keep their meanings.
  bool OutputEffects::needsFrames() const { return eligible() > 0; }

  void OutputEffects::apply() {
    const Effects& settings = config().effects;
    const std::optional<DwellVisualState> dwell = m_registry.dwellIndicator();
    // Nothing configured: touch nothing (no addon, no scene calls). The registry's counts are zero too; a bound
    // screen or cursor slot keeps a ledger instance, so it is still detached below.
    if (settings.presets.empty() && !m_registry.active() && !m_registry.persistentReferenced() && !dwell) {
      m_liveUniforms.reset();
      return;
    }
    wlr_scene_output* scene = m_output.sceneOutput();
    const bool enabled = m_output.wlr()->enabled;
    wlr_scene_output_set_effect_capture_policy(scene, settings.inCapture);
    const std::string_view screenName = m_screenSlot.effectiveName();
    const std::string_view cursorName = m_registry.cursorPreset();
    const bool suspended = m_registry.ledger().suspended();
    fx_effect_shader* screen = suspended ? nullptr : m_registry.preset(screenName, EffectKind::Screen);
    const EffectPreset* screenPreset = screen != nullptr ? m_registry.presetConfig(screenName) : nullptr;
    fx_effect_shader* cursor = suspended ? nullptr : m_registry.preset(cursorName, EffectKind::Cursor);
    const EffectPreset* cursorPreset = cursor != nullptr ? m_registry.presetConfig(cursorName) : nullptr;
    // Dwell clicks reach a lock screen, so their ring shows there too.
    fx_effect_shader* ring = dwell ? m_registry.dwellIndicatorShader() : nullptr;
    bool advancing = true;
#ifdef UMBRIEL_HARNESS
    advancing = !m_clock.frozen();
#endif
    wlr_scene_output_set_effect_time(scene, m_clock.nowMsec());
    m_timed = false;
    m_liveUniforms = screenLiveUniforms(enabled ? m_registry.liveUniforms(m_output) : nullptr, screen);
    // Register demand after the cursor program and motion history have been updated.
    const auto bind = [&](const void* owner, fx_effect_shader* shader, bool visible) {
      const bool motion = fx_effect_shader_reads(shader, "umbriel_pointer_history")
          || fx_effect_shader_reads(shader, "umbriel_pointer_path");
      const bool readsTime = shader == ring
          || fx_effect_shader_reads(shader, "umbriel_time")
          || (motion && wlr_scene_output_cursor_motion_active(scene));
      m_timed = m_timed || (readsTime && visible);
      m_registry.updateInstance(
          owner,
          {.output = &m_output,
           .visible = visible,
           .readsTime = readsTime,
           .advancing = advancing,
           .whileLocked = shader == ring}
      );
    };
    if (screenPreset != nullptr) {
      fx_animation_parameters parameters{};
      m_registry.fillTimeUniforms(parameters, m_seconds, *screenPreset, screen);
      // The last complete producer snapshot is read at frame time. The shader
      // decides what each numeric input means; nothing here is device-specific.
      if (fx_effect_shader_reads(screen, "umbriel_live_available")) {
        if (fx_uniform* available =
                fx_parameters_add_uniform(&parameters, "umbriel_live_available", FX_UNIFORM_FLOAT, 1)) {
          available->floats[0] = m_liveUniforms.has_value() ? 1.0F : 0.0F;
        }
      }
      if (m_liveUniforms) {
        for (size_t i = 0; i < m_liveUniforms->count && parameters.uniform_count < FX_UNIFORMS_MAX; ++i) {
          const fx_uniform& external = m_liveUniforms->uniforms[i];
          if (fx_uniform* uniform = fx_parameters_add_uniform(&parameters, external.name, external.type, 1)) {
            *uniform = external;
          }
        }
      }
      bind(this, screen, enabled);
      wlr_scene_output_set_screen_effect(scene, screen, &parameters);
    } else {
      wlr_scene_output_set_screen_effect(scene, nullptr, nullptr);
      m_registry.removeInstance(this);
    }
    const std::optional<EffectPointer> pointer =
        cursorPreset != nullptr || ring != nullptr ? m_registry.pointer() : std::optional<EffectPointer>();
    if (pointer) {
      fx_animation_parameters parameters{};
      int radius = 0;
      if (ring != nullptr) {
        cursor = ring;
        radius = fillDwellUniforms(parameters, *dwell);
      } else {
        m_registry.fillTimeUniforms(parameters, m_seconds, *cursorPreset, cursor);
        radius = cursorPreset->radius;
      }
      wlr_scene_output_set_cursor_effect(scene, cursor, &parameters, radius);
      // A newly set cursor program draws nothing until the pointer is pushed after it.
      wlr_scene_output_set_effect_time(scene, m_clock.nowMsec());
      wlr_scene_output_set_effect_pointer(scene, pointer->lx, pointer->ly, pointer->visible);
      bind(&m_cursorOwner, cursor, enabled && pointer->output == m_output.wlr() && pointer->visible);
    } else {
      wlr_scene_output_set_cursor_effect(scene, nullptr, nullptr, 0);
      m_registry.removeInstance(&m_cursorOwner);
    }
  }

  OutputEffects::Frame OutputEffects::beginFrame(uint64_t nowMsec) {
    // A frame advances effects when one was asked for, or when an instance here is eligible or a dynamic input change
    // is pending and the max_fps interval has elapsed, whichever timeline scheduled the frame. The output's own timer
    // supplies the frames nothing else asks for.
    Frame frame{
        .advances = m_cadence.takeRequest()
            || ((eligible() > 0 || (!m_session.hidden() && (audioPending() || liveUniformsPending())))
                && m_cadence.intervalElapsed(nowMsec))
    };
    if (frame.advances) {
      m_cadence.frameBegan(nowMsec);
    }
    // Effect time moves only on effect frames, which caps them at max_fps. It follows the clock while nothing here
    // needs frames of its own, so a new instance starts from now, and while the clock is frozen, so the first frozen
    // frame draws the frozen instant.
    frame.stamped = frame.advances || (eligible() == 0 && (m_registry.persistentReferenced() || m_registry.active()));
#ifdef UMBRIEL_HARNESS
    frame.stamped = frame.stamped || m_clock.frozen();
#endif
    if (frame.stamped) {
      m_seconds = m_registry.clockSeconds();
    }
    if (frame.advances) {
      m_audio = m_registry.audio();
      wlr_scene_output_set_effect_audio(m_output.sceneOutput(), m_audio.data());
    }
    return frame;
  }

  void OutputEffects::refresh(const Frame& frame) {
    // Live inputs are sampled for the target output's frame, not on the
    // producer's clock. Also push a final unavailable state on disconnect.
    if ((frame.stamped && m_timed) || (frame.advances && liveUniformsPending())) {
      apply();
    }
  }

  void OutputEffects::drawn(const Frame& frame) {
    if (frame.advances) {
      ++m_framesDrawn;
    }
  }

  void OutputEffects::endFrame(uint64_t nowMsec, bool failed) {
    if (!failed && (needsFrames() || audioPending() || liveUniformsPending())) {
      m_cadence.arm(nowMsec);
    } else {
      m_cadence.disarm();
    }
    m_inFrame = false;
  }

} // namespace umbriel
