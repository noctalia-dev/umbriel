#include "scene/effect_registry.h"

#include "config/change.h"
#include "config/config.h"
#include "core/animation_clock.h"
#include "core/easing.h"
#include "core/log.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/glass_shape.h"
#include "scene/output_effects.h"
#include "scene/scene_roots.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {
  namespace {
    static_assert(kMaxMaterialPasses == FX_MATERIAL_MAX_PASSES);
    // Event loops here and in change.cpp end at Overview; the slot table must agree.
    static_assert(static_cast<unsigned>(AnimationEvent::Overview) + 1 == FX_ANIMATION_SLOTS);
    static_assert(static_cast<unsigned>(AnimationEvent::Window) == FX_SLOT_WINDOW);
    static_assert(static_cast<unsigned>(AnimationEvent::BorderEffect) == FX_SLOT_BORDER_EFFECT);
    static_assert(static_cast<unsigned>(AnimationEvent::WindowsResize) == FX_SLOT_WINDOWS_RESIZE);
    static_assert(static_cast<unsigned>(AnimationEvent::Drag) == FX_SLOT_DRAG);
    static_assert(static_cast<unsigned>(AnimationEvent::WindowsIn) == FX_SLOT_WINDOWS_IN);
    static_assert(static_cast<unsigned>(AnimationEvent::WindowsOut) == FX_SLOT_WINDOWS_OUT);
    constexpr Logger kLog("effects");

    // Entering transitions fade in with progress and leaving ones fade out. Only alpha changes, uniformly, so the
    // window's shape and its analytic shadow are unaffected.
    constexpr const char* kBuiltinFade = R"(vec4 animation(vec2 uv) {
    float alpha = umbriel_direction < 0.0 ? 1.0 - umbriel_clamped_progress : umbriel_clamped_progress;
    return umbriel_sample(uv) * alpha;
})";

    // Crossfades the frozen pre-resize frame into the resized live frame. Alpha is blended in one pass so
    // translucent windows and analytic shadows stay artifact-free.
    constexpr const char* kResizeCrossfade = R"(vec4 animation(vec2 uv) {
    return mix(umbriel_sample_previous(uv), umbriel_sample(uv), umbriel_clamped_progress);
})";

    // Interpolate the window's two end spans with a flat tangent at each end. Inverse mapping keeps the
    // window and its decoration on the same curve. Horizontal motion uses transposed coordinates.
    constexpr const char* kMinimizeTaper = R"(uniform vec4 umbriel_minimize_edges;
vec4 animation(vec2 uv) {
  bool side = umbriel_direction < 0.0;
  vec2 p = side ? uv.yx : uv;
  vec2 span = mix(umbriel_minimize_edges.xy, umbriel_minimize_edges.zw, smoothstep(0.0, 1.0, p.y));
  float across = (p.x - span.x) / max(span.y - span.x, 0.00001);
  float distanceToEdge = min(p.x - span.x, span.y - p.x) * (side ? umbriel_size.y : umbriel_size.x);
  vec2 source = vec2(clamp(across, 0.0, 1.0), p.y);
  return umbriel_sample(side ? source.yx : source) * clamp(distanceToEdge + 0.5, 0.0, 1.0);
})";

    // The drag slot's built-in program. uv spans the drawn rectangle (node plus
    // expand); the inverse lookup contracts by DragPhysics::kContraction per step,
    // so 22 steps reach 0.1 px on a 200 px displacement and most fragments stop
    // earlier. The CPU converts the control net to power coefficients once per
    // update; Horner evaluation keeps the per-fragment inverse lookup cheap.
    // Uniform indices are constants for GLSL ES 1.00.
    constexpr const char* kDeformation = R"(uniform vec2 umbriel_deformation[16];
vec2 physics_row(float t, vec2 a, vec2 b, vec2 c, vec2 d) {
  return a + t * (b + t * (c + t * d));
}
vec2 physics_offset(vec2 p) {
  p = clamp(p, 0.0, 1.0);
  vec2 a = physics_row(p.x, umbriel_deformation[0], umbriel_deformation[1], umbriel_deformation[2], umbriel_deformation[3]);
  vec2 b = physics_row(p.x, umbriel_deformation[4], umbriel_deformation[5], umbriel_deformation[6], umbriel_deformation[7]);
  vec2 c = physics_row(p.x, umbriel_deformation[8], umbriel_deformation[9], umbriel_deformation[10], umbriel_deformation[11]);
  vec2 d = physics_row(p.x, umbriel_deformation[12], umbriel_deformation[13], umbriel_deformation[14], umbriel_deformation[15]);
  return physics_row(p.y, a, b, c, d);
}
vec4 animation(vec2 uv) {
  vec2 inner = (uv - umbriel_expand) / (1.0 - 2.0 * umbriel_expand);
  vec2 source = inner;
  for (int i = 0; i < 22; i++) {
    vec2 next = inner - physics_offset(source);
    bool done = all(lessThan(abs(next - source), vec2(1e-5)));
    source = next;
    if (done) break;
  }
  return umbriel_sample(source * (1.0 - 2.0 * umbriel_expand) + umbriel_expand);
})";

    // A ring around the pointer that fills clockwise with the dwell and shrinks away once it clicks.
    constexpr const char* kDwellIndicator = R"(uniform vec4 color;
uniform float dwell_progress;
uniform float clicked_progress;
uniform float stroke_width;
uniform float outer_radius;

vec4 cursor(vec2 uv) {
  vec2 p = (uv - 0.5) * umbriel_size;
  float r = length(p);

  float current_outer_r = outer_radius * (1.0 - clamp(clicked_progress, 0.0, 1.0));
  if (current_outer_r <= 0.0) {
    return umbriel_sample(uv);
  }

  float half_w = min(stroke_width * 0.5, current_outer_r * 0.5);
  float ring_r = max(current_outer_r - half_w, 0.0);

  float d_radial = abs(r - ring_r) - half_w;
  float px = 1.0 / max(umbriel_scale, 1.0);
  float alpha_radial =
      (1.0 - smoothstep(-0.5 * px, 0.5 * px, d_radial)) * clamp(current_outer_r, 0.0, 1.0);

  float progress = clamp(dwell_progress, 0.0, 1.0);
  float alpha_arc = 0.0;
  if (progress >= 1.0) {
    alpha_arc = 1.0;
  } else if (progress > 0.0 && r >= 0.001) {
    float pi = 3.141592653589793;
    float two_pi = 6.283185307179586;
    float angle = atan(p.x, -p.y);
    if (angle < 0.0) {
      angle += two_pi;
    }

    float half_sweep = progress * pi;
    float delta = mod(angle - half_sweep + pi, two_pi) - pi;
    float arc_dist = (half_sweep - abs(delta)) * r;
    float arc_len = half_sweep * r * 2.0;
    float gap_len = (pi - half_sweep) * r * 2.0;
    alpha_arc = smoothstep(-0.5 * px, 0.5 * px, arc_dist) * clamp(arc_len, 0.0, 1.0);
    alpha_arc = max(alpha_arc, 1.0 - clamp(gap_len, 0.0, 1.0));
  }

  vec4 ring = color * (alpha_radial * alpha_arc);
  vec4 bg = umbriel_sample(uv);
  return ring + bg * (1.0 - ring.a);
})";

    // Slide keeps per-buffer alpha: its opacity curve differs from the lifecycle progress.
    bool builtinFadeApplies(const AnimationConfig& settings, AnimationEvent event) {
      return settings.enabled
          && ((event == AnimationEvent::WindowsIn && settings.windowsIn.enabled && !settings.windowsIn.isSlide())
              || (event == AnimationEvent::WindowsOut
                  && settings.windowsOut.enabled
                  && !settings.windowsOut.isSlide()));
    }

    // The events a rule can enable for one window at a time; every other event is gated by its own global flag.
    bool isPerWindowAnimation(AnimationEvent event) {
      switch (event) {
      case AnimationEvent::WindowsIn:
      case AnimationEvent::WindowsOut:
      case AnimationEvent::WindowsMove:
      case AnimationEvent::Border:
      case AnimationEvent::DimUnfocused:
        return true;
      default:
        return false;
      }
    }

    bool deformationEnabled(const AnimationConfig& settings) {
      return settings.enabled && (settings.windowsDrag.physics || settings.windowsResize.physics);
    }

    fx_effect_kind toFxKind(EffectKind kind) {
      switch (kind) {
      case EffectKind::Animation:
        return FX_EFFECT_ANIMATION;
      case EffectKind::Border:
        return FX_EFFECT_BORDER;
      case EffectKind::Backdrop:
        return FX_EFFECT_BACKDROP;
      case EffectKind::Window:
        return FX_EFFECT_WINDOW;
      case EffectKind::Screen:
        return FX_EFFECT_SCREEN;
      case EffectKind::Cursor:
        return FX_EFFECT_CURSOR;
      }
      return FX_EFFECT_ANIMATION;
    }

    // Which effect a window or layer event runs: the one configured for it unless a rule names another.
    struct LifecycleEffect {
      AnimationEvent event;
      const std::string* override = nullptr;
      bool builtinFade = false;
    };

    template <typename Value>
    void bind(
        const EffectRegistry& registry, wlr_scene_node* node, const LifecycleEffect& effect, const Value& value,
        float progress, float direction
    ) {
      if (node == nullptr) {
        return;
      }
      fx_animation_parameters parameters{};
      parameters.progress = progress;
      parameters.linear_progress = static_cast<float>(value.progress());
      parameters.direction = direction;
      parameters.transition_id = value.transitionId();
      std::ranges::copy(value.shaderSeed(), parameters.random_seed);
      fx_effect_shader* shader =
          value.animating() ? registry.lifecycleEffect(effect.event, effect.override, effect.builtinFade) : nullptr;
      // A preset bound to this event gets the shared uniforms too: umbriel_time (when it reads it) and, for
      // palette = true, the [colors] palette. The built-in fade has no preset and reads neither.
      if (shader != nullptr) {
        if (const EffectPreset* preset = registry.animationPreset(effect.event, effect.override)) {
          registry.fillTimeUniforms(parameters, registry.clockSeconds(), *preset, shader);
        }
      }
      wlr_scene_node_set_animation(node, static_cast<unsigned>(effect.event), shader, &parameters);
    }
  } // namespace

  EffectRegistry::EffectRegistry(const AnimationClock& clock, const DesktopOutputs& outputs, Hooks hooks)
      : m_clock(clock), m_outputs(outputs), m_hooks(std::move(hooks)) {}

  EffectRegistry::~EffectRegistry() { clear(); }

  void EffectRegistry::clear() {
    m_programs.clear();
    m_builtinFade.reset();
    m_resizeCrossfade.reset();
    m_minimizeTaper.reset();
    m_dwellIndicator.reset();
    dropDeformation();
    m_persistentReferenced = false;
    m_inPlaceReferenced = false;
    m_cursorActive = false;
    m_renderer = nullptr;
  }

  void EffectRegistry::attachRoots(SceneRoots& roots) {
    m_roots = &roots;
    syncLightLayer();
  }

  void EffectRegistry::updateCursorActive() {
    m_cursorActive = preset(cursorPreset(), EffectKind::Cursor) != nullptr && !m_ledger.suspended();
  }

  void EffectRegistry::setAudio(const EffectAudio& audio) {
    if (m_audio == audio) {
      return;
    }
    m_audio = audio;
    for (DesktopOutput* output : m_outputs.all()) {
      output->effects().audioChanged();
    }
  }

  const LiveEffectUniforms* EffectRegistry::liveUniforms(const DesktopOutput& output) const {
    const auto it = m_liveUniforms.find(&output);
    return it != m_liveUniforms.end() ? &it->second : nullptr;
  }

  void EffectRegistry::setLiveUniforms(DesktopOutput& output, const std::optional<LiveEffectUniforms>& snapshot) {
    if (snapshot) {
      if (const auto* current = liveUniforms(output); current != nullptr && *current == *snapshot) {
        return;
      }
      m_liveUniforms.insert_or_assign(&output, *snapshot);
    } else if (m_liveUniforms.erase(&output) == 0) {
      return;
    }
    output.effects().liveUniformsChanged();
  }

  void EffectRegistry::setSuspended(bool suspended) {
    m_ledger.setSuspended(suspended);
    updateCursorActive();
  }

  void EffectRegistry::removeOutput(const DesktopOutput* output) {
    m_liveUniforms.erase(output);
    m_ledger.removeOutput(output);
    if (m_pointerWlrOutput == output->wlr()) {
      m_pointerWlrOutput = nullptr;
    }
  }

  void EffectRegistry::referencedNames(std::vector<std::string>& names) const {
    const Config& settings = config();
    const auto add = [&](std::string_view name) {
      if (!name.empty() && name != kEffectOff && std::ranges::find(names, name) == names.end()) {
        names.emplace_back(name);
      }
    };
    add(settings.effects.border);
    add(settings.effects.window);
    add(settings.effects.backdrop);
    add(settings.effects.screen);
    add(settings.effects.screenCast);
    add(settings.effects.cursor);
    for (const WindowRule& rule : settings.windowRules) {
      add(rule.borderEffect.value_or(""));
      add(rule.windowEffect.value_or(""));
      add(rule.backdropEffect.value_or(""));
      add(rule.animationWindowsInEffect.value_or(""));
      add(rule.animationWindowsOutEffect.value_or(""));
      add(rule.animationWindowsMoveEffect.value_or(""));
      add(rule.animationBorderEffect.value_or(""));
      add(rule.animationDimUnfocusedEffect.value_or(""));
    }
    for (const LayerRule& rule : settings.layerRules) {
      add(rule.backdropEffect.value_or(""));
    }
    for (const OutputRule& rule : settings.outputs) {
      add(rule.screenEffect.value_or(""));
      add(rule.screenCastEffect.value_or(""));
    }
    const auto ruleEnables = [&settings](AnimationEvent event) {
      return std::ranges::any_of(settings.windowRules, [event](const WindowRule& rule) {
        switch (event) {
        case AnimationEvent::WindowsIn:
          return rule.animationWindowsInEnabled.value_or(false);
        case AnimationEvent::WindowsOut:
          return rule.animationWindowsOutEnabled.value_or(false);
        case AnimationEvent::WindowsMove:
          return rule.animationWindowsMoveEnabled.value_or(false);
        case AnimationEvent::Border:
          return rule.animationBorderEnabled.value_or(false);
        case AnimationEvent::DimUnfocused:
          return rule.animationDimUnfocusedEnabled.value_or(false);
        default:
          return false;
        }
      });
    };
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; ++slot) {
      const auto event = static_cast<AnimationEvent>(slot);
      const auto binding = settings.animation.eventEffect(event);
      // A rule can enable a window whose global event is off, so that window keeps the event's global effect and
      // prepare() compiles the preset it would use.
      if (binding.effect != nullptr && settings.animation.enabled && (binding.enabled || ruleEnables(event))) {
        add(*binding.effect);
      }
    }
    for (const std::string& name : configuredEffectActionRoots(settings)) {
      add(name);
    }
    for (const std::string& name : m_hooks.runtimeSelectors()) {
      add(name);
    }
    for (const EffectPool& pool : settings.effects.pools) {
      if (std::ranges::find(names, pool.name) != names.end()) {
        for (const std::string& member : pool.members) {
          add(member);
        }
      }
    }
    // A referenced border preset pulls its overlay in. Overlays name window presets, which carry none of their own.
    for (const EffectPreset& preset : settings.effects.presets) {
      if (!preset.overlay.empty() && std::ranges::find(names, preset.name) != names.end()) {
        add(preset.overlay);
      }
    }
  }

  void EffectRegistry::compile(const EffectPreset& preset) {
    auto [slot, inserted] = m_programs.try_emplace(preset.name);
    Entry& entry = slot->second;
    if (!inserted && entry.matches(preset)) {
      return;
    }
    entry.kind = preset.kind;
    entry.code = preset.shader.code;
    entry.passes = preset.passes;
    entry.backdropInput = preset.backdropInput;
    entry.still = Entry::stillBorder(preset);
    entry.shader.reset();
    if (preset.inert()) {
      return;
    }
    const auto compilePass = [&](const ShaderSource& source) {
      const std::string label = source.file.empty() ? "effects.preset." + preset.name : source.file.string();
      return std::unique_ptr<fx_effect_shader, decltype(&fx_effect_shader_unref)>{
          fx_effect_shader_create(m_renderer, toFxKind(preset.kind), source.code.c_str(), label.c_str()),
          fx_effect_shader_unref
      };
    };
    entry.shader = compilePass(preset.shader);
    if (entry.shader != nullptr) {
      for (const auto& source : preset.passes) {
        const auto pass = compilePass(source);
        if (!fx_effect_shader_append_pass(entry.shader.get(), pass.get())) {
          entry.shader.reset();
          break;
        }
      }
    }
    if (entry.shader != nullptr && preset.kind == EffectKind::Backdrop) {
      fx_effect_shader_set_backdrop_input(
          entry.shader.get(), preset.backdropInput.blurRadius, preset.backdropInput.blurPasses,
          preset.backdropInput.padding
      );
    }
    // A still border leaves the window its analytic shadow. Casting one through the program would capture and blur
    // the whole window again on every client commit, for a silhouette that never changes. A program that never reads
    // umbriel_time is as still as one that holds it; one that reads audio or its previous frame can change without it.
    const bool stillSilhouette = preset.kind == EffectKind::Border
        && fx_effect_shader_cacheable(entry.shader.get())
        && (entry.still || !fx_effect_shader_reads(entry.shader.get(), "umbriel_time"));
    fx_effect_shader_set_shape_preserving(entry.shader.get(), stillSilhouette);
    if (entry.shader == nullptr) {
      kLog.error(
          "effect preset '{}' ({}) failed to compile; rendering plainly", preset.name, effectKindName(preset.kind)
      );
    }
  }

  void EffectRegistry::prepare(wlr_renderer* renderer) {
    if (renderer != m_renderer) {
      // Programs belong to one GL context. A new renderer starts from nothing.
      m_programs.clear();
      m_builtinFade.reset();
      m_resizeCrossfade.reset();
      m_minimizeTaper.reset();
      m_dwellIndicator.reset();
      dropDeformation();
      m_renderer = renderer;
    }
    const Config& settings = config();
    std::vector<std::string> names;
    referencedNames(names);
    std::erase_if(m_programs, [&](const auto& item) { return std::ranges::find(names, item.first) == names.end(); });
    for (const std::string& name : names) {
      if (const EffectPreset* preset = findEffectPreset(settings.effects, name)) {
        compile(*preset);
      }
    }
    m_persistentReferenced = std::ranges::any_of(m_programs, [](const auto& item) {
      return item.second.kind != EffectKind::Animation && item.second.shader != nullptr;
    });
    m_inPlaceReferenced = std::ranges::any_of(m_programs, [](const auto& item) {
      const EffectKind kind = item.second.kind;
      return (kind == EffectKind::Window
              || kind == EffectKind::Backdrop
              || kind == EffectKind::Screen
              || kind == EffectKind::Cursor)
          && item.second.shader != nullptr;
    });
    updateCursorActive();
    const bool fadeNeeded = builtinFadeApplies(settings.animation, AnimationEvent::WindowsIn)
        || builtinFadeApplies(settings.animation, AnimationEvent::WindowsOut)
        || std::ranges::any_of(settings.windowRules, [](const WindowRule& rule) {
                              // A rule-enabled animation needs the fade program even without a style, so prepare()
                              // compiles it; without it the window appears at full opacity.
                              return rule.animationWindowsInEnabled.value_or(false)
                                  || rule.animationWindowsOutEnabled.value_or(false)
                                  || rule.animationWindowsInStyle.has_value()
                                  || rule.animationWindowsOutStyle.has_value()
                                  || rule.animationWindowsInEffect.has_value()
                                  || rule.animationWindowsOutEffect.has_value();
                            });
    if (fadeNeeded && m_builtinFade == nullptr) {
      m_builtinFade = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kBuiltinFade, "animation.builtin_fade"),
          fx_effect_shader_unref
      };
      fx_effect_shader_set_shape_preserving(m_builtinFade.get(), true);
    } else if (!fadeNeeded) {
      m_builtinFade.reset();
    }
    const bool resizeNeeded = settings.animation.enabled
        && (settings.animation.windowsResize.enabled
            || std::ranges::any_of(settings.windowRules, [](const WindowRule& rule) {
                 return rule.animationWindowsResizeEnabled.value_or(false);
               }));
    if (resizeNeeded && m_resizeCrossfade == nullptr) {
      m_resizeCrossfade = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kResizeCrossfade, "animation.windows_resize"),
          fx_effect_shader_unref
      };
      if (m_resizeCrossfade != nullptr) {
        fx_effect_shader_set_shape_preserving(m_resizeCrossfade.get(), true);
      }
    } else if (!resizeNeeded) {
      m_resizeCrossfade.reset();
    }
    const auto& minimize = settings.animation.windowsMinimize;
    const bool taperNeeded = settings.animation.enabled && minimize.enabled && minimize.scale < 1.0;
    if (taperNeeded && m_minimizeTaper == nullptr) {
      m_minimizeTaper = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kMinimizeTaper, "animation.windows_minimize"),
          fx_effect_shader_unref
      };
      if (m_minimizeTaper != nullptr) {
        fx_effect_shader_set_bounded(m_minimizeTaper.get(), true);
      }
    } else if (!taperNeeded) {
      m_minimizeTaper.reset();
    }
    const bool indicatorNeeded = settings.input.dwellClick.indicator.enabled;
    if (indicatorNeeded && m_dwellIndicator == nullptr) {
      m_dwellIndicator = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_CURSOR, kDwellIndicator, "cursor.dwell_indicator"),
          fx_effect_shader_unref
      };
    } else if (!indicatorNeeded) {
      m_dwellIndicator.reset();
    }
    if (!deformationEnabled(settings.animation)) {
      dropDeformation();
    } else if (!m_deformationCompiled) {
      m_deformationCompiled = true;
      m_deformation = {
          fx_effect_shader_create(m_renderer, FX_EFFECT_ANIMATION, kDeformation, "animation.deformation"),
          fx_effect_shader_unref
      };
      if (m_deformation == nullptr) {
        kLog.error("the drag physics program failed to compile; dragged or resized windows stay rigid");
      } else {
        fx_effect_shader_set_bounded(m_deformation.get(), true);
      }
    }
    syncLightLayer();
    applyOutputEffects();
    for (const DesktopOutput* output : m_outputs.all()) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  void EffectRegistry::applyOutputEffects() {
    for (DesktopOutput* output : m_outputs.all()) {
      output->effects().apply();
    }
  }

  void EffectRegistry::pointerMoved(double lx, double ly, bool visible) {
    // History that starts here needs its instance re-bound so it asks for fade frames; while it lasts, those frames
    // re-bind it and drop the request once it expires.
    bool motionStarted = false;
    for (const DesktopOutput* output : m_outputs.all()) {
      wlr_scene_output* sceneOutput = output->sceneOutput();
      const bool motionBefore = wlr_scene_output_cursor_motion_active(sceneOutput);
      wlr_scene_output_set_effect_time(sceneOutput, m_clock.nowMsec());
      wlr_scene_output_set_effect_pointer(sceneOutput, lx, ly, visible);
      motionStarted = motionStarted || (!motionBefore && wlr_scene_output_cursor_motion_active(sceneOutput));
    }
    // The cursor instance's visibility follows the output under the pointer.
    const wlr_output* under = wlr_output_layout_output_at(m_outputs.layout(), lx, ly);
    if (under != m_pointerWlrOutput || visible != m_pointerVisible || motionStarted) {
      m_pointerWlrOutput = under;
      m_pointerVisible = visible;
      applyOutputEffects();
    }
  }

  void EffectRegistry::updateInstance(const void* owner, const EffectInstanceState& state) {
    const unsigned before = m_ledger.eligible(state.output);
    m_ledger.update(owner, state);
    if (before == 0 && m_ledger.eligible(state.output) > 0) {
      for (DesktopOutput* output : m_outputs.all()) {
        if (output == state.output) {
          output->effects().requestFrame();
        }
      }
    }
  }

  void EffectRegistry::removeInstance(const void* owner) { m_ledger.remove(owner); }

  void EffectRegistry::retainRequirements(const fx_effect_requirements& requirements) {
    m_retainedPersistent += requirements.persistent ? 1U : 0U;
    m_retainedInPlace += requirements.in_place ? 1U : 0U;
    m_retainedLight += requirements.light ? 1U : 0U;
    if (requirements.light) {
      syncLightLayer();
    }
  }

  void EffectRegistry::releaseRequirements(const fx_effect_requirements& requirements) {
    m_retainedPersistent -= requirements.persistent ? 1U : 0U;
    m_retainedInPlace -= requirements.in_place ? 1U : 0U;
    m_retainedLight -= requirements.light ? 1U : 0U;
    if (requirements.light) {
      syncLightLayer();
    }
  }

  void EffectRegistry::syncLightLayer() {
    const bool lit = std::ranges::any_of(config().effects.presets, [this](const EffectPreset& entry) {
      return entry.light && preset(entry.name, EffectKind::Border) != nullptr;
    });
    if (m_roots != nullptr) {
      m_roots->setEffectLight(lit || m_retainedLight > 0);
    }
  }

  fx_effect_shader* EffectRegistry::preset(std::string_view name, EffectKind kind) const {
    const auto entry = m_programs.find(name);
    return entry != m_programs.end() && entry->second.kind == kind ? entry->second.shader.get() : nullptr;
  }

  std::string_view EffectRegistry::programState(std::string_view name) const {
    const EffectPreset* configured = presetConfig(name);
    if (configured == nullptr || configured->inert()) {
      return "inert";
    }
    const auto entry = m_programs.find(name);
    if (entry == m_programs.end() || !entry->second.matches(*configured)) {
      return "unreferenced";
    }
    return entry->second.shader != nullptr ? "compiled" : "failed";
  }

  const EffectPreset* EffectRegistry::presetConfig(std::string_view name) const {
    return findEffectPreset(config().effects, name);
  }

  fx_effect_shader* EffectRegistry::animationEffect(AnimationEvent event, const std::string* effectOverride) const {
    if (effectOverride != nullptr) {
      return effectOverride->empty() ? nullptr : preset(*effectOverride, EffectKind::Animation);
    }
    const AnimationConfig& settings = config().animation;
    const auto binding = settings.eventEffect(event);
    // Per-window events are gated per window: a rule can enable one whose global flag is off, and that window still
    // uses the event's global effect.
    const bool applies = binding.enabled || isPerWindowAnimation(event);
    if (binding.effect == nullptr || !settings.enabled || !applies || binding.effect->empty()) {
      return nullptr;
    }
    return preset(*binding.effect, EffectKind::Animation);
  }

  fx_effect_shader*
  EffectRegistry::lifecycleEffect(AnimationEvent event, const std::string* effectOverride, bool builtinFade) const {
    if (fx_effect_shader* custom = animationEffect(event, effectOverride)) {
      return custom;
    }
    return builtinFade ? m_builtinFade.get() : nullptr;
  }

  void EffectRegistry::dropDeformation() {
    m_deformation.reset();
    m_deformationCompiled = false;
  }

  fx_effect_shader* EffectRegistry::deformationShader() const {
    return deformationEnabled(config().animation) ? m_deformation.get() : nullptr;
  }

  fx_effect_shader* EffectRegistry::resizeCrossfadeShader() const {
    return config().animation.enabled ? m_resizeCrossfade.get() : nullptr;
  }

  const EffectPreset* EffectRegistry::animationPreset(AnimationEvent event, const std::string* effectOverride) const {
    if (effectOverride != nullptr) {
      return effectOverride->empty() ? nullptr : findEffectPreset(config().effects, *effectOverride);
    }
    const auto binding = config().animation.eventEffect(event);
    return binding.effect != nullptr && !binding.effect->empty() ? findEffectPreset(config().effects, *binding.effect)
                                                                 : nullptr;
  }

  float EffectRegistry::clockSeconds() const {
    const uint64_t now = m_clock.nowMsec();
    if (!m_clockEpochSet) {
      m_clockEpochMsec = now;
      m_clockEpochSet = true;
    }
    return effectClockSeconds(now, m_clockEpochMsec);
  }

  void EffectRegistry::fillBackdropUniforms(
      fx_animation_parameters& parameters, float seconds, const EffectPreset& preset, const fx_effect_shader* shader,
      const std::vector<GlassBody>* bodies
  ) const {
    fillTimeUniforms(parameters, seconds, preset, shader);
    if (fx_effect_shader_reads(shader, "umbriel_region_area")) {
      fillShapeUniforms(parameters, bodies);
    }
    if (fx_effect_shader_reads(shader, "umbriel_glass")) {
      auto* lens = fx_parameters_add_uniform(&parameters, "umbriel_glass", FX_UNIFORM_VEC4, 3);
      if (lens != nullptr && preset.glass) {
        const auto& glass = *preset.glass;
        lens->floats[0] = static_cast<float>(glass.refraction);
        lens->floats[1] = static_cast<float>(glass.bezel);
        lens->floats[2] = static_cast<float>(glass.dispersion);
        lens->floats[3] = static_cast<float>(glass.highlight);
        lens->floats[4] = static_cast<float>(glass.outline);
        std::ranges::copy(glass.tint, &lens->floats[8]);
      }
    }
  }

  void EffectRegistry::fillTimeUniforms(
      fx_animation_parameters& parameters, float seconds, const EffectPreset& preset, const fx_effect_shader* shader
  ) const {
    if (fx_effect_shader_reads(shader, "umbriel_time")) {
      if (fx_uniform* time = fx_parameters_add_uniform(&parameters, "umbriel_time", FX_UNIFORM_FLOAT, 1)) {
        time->floats[0] = seconds;
      }
    }
    if (!preset.palette) {
      return;
    }
    const auto palette = effectPalette(config().colors);
    if (fx_uniform* colors = fx_parameters_add_uniform(&parameters, "umbriel_palette", FX_UNIFORM_VEC4, 4)) {
      for (size_t i = 0; i < palette.size(); ++i) {
        std::ranges::copy(palette[i], &colors->floats[i * 4]);
      }
    }
    if (fx_uniform* count = fx_parameters_add_uniform(&parameters, "umbriel_palette_count", FX_UNIFORM_INT, 1)) {
      count->ints[0] = static_cast<int32_t>(palette.size());
    }
  }

  void EffectRegistry::bindAnimation(
      wlr_scene_node* node, AnimationEvent event, const AnimatedValue& value, float direction,
      const std::string* effectOverride, bool builtinFade
  ) const {
    const double distance = value.target() - value.from();
    const auto progress = static_cast<float>(
        distance != 0.0 ? (value.current() - value.from()) / distance : evaluateCurve(value.curve(), value.progress())
    );
    bind(
        *this, node, {event, effectOverride, builtinFade}, value, progress,
        direction != 0.0F ? direction : (distance < 0.0 ? -1.0F : 1.0F)
    );
  }

  void EffectRegistry::bindAnimation(
      wlr_scene_node* node, AnimationEvent event, const AnimatedColor& value, float direction,
      const std::string* effectOverride, bool builtinFade
  ) const {
    bind(
        *this, node, {event, effectOverride, builtinFade}, value,
        static_cast<float>(evaluateCurve(value.curve(), value.progress())), direction
    );
  }

} // namespace umbriel
