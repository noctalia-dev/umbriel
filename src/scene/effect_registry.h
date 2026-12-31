#pragma once

#include "config/effects.h"
#include "core/animated_color.h"
#include "core/animated_value.h"
#include "scene/dwell_indicator.h"
#include "scene/effect_audio.h"
#include "scene/effect_ledger.h"
#include "scene/live_effect_uniforms.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct fx_effect_shader;
struct fx_effect_requirements;
struct fx_animation_parameters;
struct wlr_output;
struct wlr_scene_node;
struct wlr_renderer;

namespace umbriel {

  class AnimationClock;
  class DesktopOutput;
  class DesktopOutputs;
  class SceneRoots;
  struct GlassBody;

  // Where the pointer is, in layout coordinates.
  struct EffectPointer {
    double lx = 0.0;
    double ly = 0.0;
    bool visible = false;
    const wlr_output* output = nullptr;
  };

  // One compiled program per referenced preset for the current renderer, plus
  // the built-in lifecycle fade. Prepares at startup, on reload with the
  // effects or animation flags, and after renderer recovery; never compiles in
  // a render callback. Failures are cached as null with a diagnostic.
  class EffectRegistry {
  public:
    // What the selections and the pointer, which live above the scene, decide.
    struct Hooks {
      // The preset the session's cursor slot runs.
      std::function<std::string_view()> cursorPreset;
      // Presets and pools chosen at run time, which need programs even when the configuration names them nowhere else.
      std::function<std::vector<std::string>()> runtimeSelectors;
      // Empty while there is no pointer.
      std::function<std::optional<EffectPointer>()> pointer;
      // Empty while no dwell click shows its progress ring, which takes the cursor slot.
      std::function<std::optional<DwellVisualState>()> dwellIndicator;
    };

    // Held while an output builds a frame. Focus and rules can change under its callbacks; an effect selection they
    // ask for waits until the frame is done.
    class FrameScope {
    public:
      explicit FrameScope(EffectRegistry& registry) : m_registry(registry) { ++m_registry.m_framesBuilding; }
      ~FrameScope() { --m_registry.m_framesBuilding; }
      FrameScope(const FrameScope&) = delete;
      FrameScope& operator=(const FrameScope&) = delete;

    private:
      EffectRegistry& m_registry;
    };

    EffectRegistry(const AnimationClock& clock, const DesktopOutputs& outputs, Hooks hooks);
    ~EffectRegistry();
    EffectRegistry(const EffectRegistry&) = delete;
    EffectRegistry& operator=(const EffectRegistry&) = delete;

    void prepare(wlr_renderer* renderer);
    void clear();
    wlr_renderer* renderer() const { return m_renderer; }
    // The scene whose border light layer follows the programs. Programs are prepared before it exists.
    void attachRoots(SceneRoots& roots);
    bool buildingFrame() const { return m_framesBuilding != 0; }

    // The program for `name`, or null when the preset is off, inert, of another kind, or failed to compile.
    fx_effect_shader* preset(std::string_view name, EffectKind kind) const;
    const EffectPreset* presetConfig(std::string_view name) const;
    std::string_view programState(std::string_view name) const;
    // The preset bound to an animation event through `effect =`, or null.
    fx_effect_shader* animationEffect(AnimationEvent event, const std::string* effectOverride = nullptr) const;
    // The program a lifecycle fade composes through: the event's preset, or with `builtinFade` a built-in fade applying
    // the lifecycle alpha to the whole window. Null when buffers fade individually; prepare() compiles every program.
    fx_effect_shader*
    lifecycleEffect(AnimationEvent event, const std::string* effectOverride = nullptr, bool builtinFade = false) const;
    // The drag slot's built-in deformation program, compiled by prepare() for the current renderer. Null while
    // animations are off, while neither windows_drag nor windows_resize enables physics, or when it failed to compile.
    fx_effect_shader* deformationShader() const;
    // The resize slot's built-in crossfade program, compiled by prepare() for the current renderer. Null while
    // animations are off, while neither [animation] nor a rule enables windows_resize, or when it failed to compile.
    fx_effect_shader* resizeCrossfadeShader() const;
    fx_effect_shader* minimizeTaperShader() const { return m_minimizeTaper.get(); }
    // Null when it failed to compile.
    fx_effect_shader* dwellIndicatorShader() const { return m_dwellIndicator.get(); }
    // The preset bound to an animation event through `effect =`, or null (also null for the built-in fade).
    const EffectPreset* animationPreset(AnimationEvent event, const std::string* effectOverride = nullptr) const;
    // The animation clock in seconds, read only when a program needs it. Measured from an epoch
    // taken on the first call, so the millisecond count backing it can exceed a float's exact
    // integer range without the returned value losing precision.
    float clockSeconds() const;
    // Adds `umbriel_time` when `shader` reads it, and the `[colors]` palette for palette presets.
    void fillTimeUniforms(
        fx_animation_parameters& parameters, float seconds, const EffectPreset& preset, const fx_effect_shader* shader
    ) const;

    // Backdrops also get the preset lens and optional geometry of the layer's client region.
    void fillBackdropUniforms(
        fx_animation_parameters& parameters, float seconds, const EffectPreset& preset, const fx_effect_shader* shader,
        const std::vector<GlassBody>* bodies = nullptr
    ) const;

    bool active() const { return m_ledger.active() > 0; }
    // Prepared programs and retained snapshots both keep rendering requirements alive.
    bool persistentReferenced() const { return m_persistentReferenced || m_retainedPersistent > 0; }
    bool inPlaceReferenced() const {
      return m_inPlaceReferenced || m_retainedInPlace > 0 || dwellIndicator().has_value();
    }
    // Pointer motion reaches outputs only while the selected cursor effect or the dwell ring is active.
    bool cursorEffectActive() const { return m_cursorActive || dwellIndicator().has_value(); }
    std::string_view cursorPreset() const { return m_hooks.cursorPreset(); }
    std::optional<EffectPointer> pointer() const { return m_hooks.pointer(); }
    std::optional<DwellVisualState> dwellIndicator() const { return m_hooks.dwellIndicator(); }
    EffectLedger& ledger() { return m_ledger; }
    void setSuspended(bool suspended);
    void setAudio(const EffectAudio& audio);
    const EffectAudio& audio() const { return m_audio; }
    void setLiveUniforms(DesktopOutput& output, const std::optional<LiveEffectUniforms>& snapshot);
    const LiveEffectUniforms* liveUniforms(const DesktopOutput& output) const;
    // Binds `event`'s slot on `node` to its lifecycle effect while `value` animates, and clears it otherwise. For an
    // AnimatedValue, a zero `direction` follows the sign of the value's travel.
    void bindAnimation(
        wlr_scene_node* node, AnimationEvent event, const AnimatedValue& value, float direction = 0.0F,
        const std::string* effectOverride = nullptr, bool builtinFade = false
    ) const;
    void bindAnimation(
        wlr_scene_node* node, AnimationEvent event, const AnimatedColor& value, float direction,
        const std::string* effectOverride = nullptr, bool builtinFade = false
    ) const;
    // Records an instance; schedules its output's effect frame when that output gains its first eligible instance.
    void updateInstance(const void* owner, const EffectInstanceState& state);
    void removeInstance(const void* owner);
    void removeOutput(const DesktopOutput* output);
    void retainRequirements(const fx_effect_requirements& requirements);
    void releaseRequirements(const fx_effect_requirements& requirements);
    // Pushes the output-level effect settings to every output.
    void applyOutputEffects();
    // Forwards the pointer to every output's cursor slot; call only while cursorEffectActive().
    void pointerMoved(double lx, double ly, bool visible);
    // The last forwarded pointer is out of date: the next pointerMoved() re-applies every output.
    void forgetPointerOutput() { m_pointerWlrOutput = nullptr; }

  private:
    struct Entry {
      EffectKind kind = EffectKind::Animation;
      std::string code;
      std::vector<ShaderSource> passes;
      BackdropInput backdropInput;
      bool still = false;                       // a border preset that holds umbriel_time
      std::shared_ptr<fx_effect_shader> shader; // null once compilation failed

      bool matches(const EffectPreset& preset) const {
        return kind == preset.kind
            && code == preset.shader.code
            && passes == preset.passes
            && backdropInput == preset.backdropInput
            && still == stillBorder(preset);
      }
      static bool stillBorder(const EffectPreset& preset) {
        return preset.kind == EffectKind::Border && (!preset.animated || preset.speed <= 0.0F);
      }
    };
    void compile(const EffectPreset& preset);
    void referencedNames(std::vector<std::string>& names) const;
    void updateCursorActive();
    // Keep the light layer while prepared programs or snapshots require it.
    void syncLightLayer();
    // Forgets the deformation program so the next prepare() that needs it compiles afresh.
    void dropDeformation();

    const AnimationClock& m_clock;
    const DesktopOutputs& m_outputs;
    Hooks m_hooks;
    SceneRoots* m_roots = nullptr;
    wlr_renderer* m_renderer = nullptr;
    unsigned m_framesBuilding = 0;
    std::map<std::string, Entry, std::less<>> m_programs;
    std::shared_ptr<fx_effect_shader> m_builtinFade;
    std::shared_ptr<fx_effect_shader> m_deformation; // null once compilation failed
    std::shared_ptr<fx_effect_shader> m_resizeCrossfade;
    std::shared_ptr<fx_effect_shader> m_minimizeTaper;
    std::shared_ptr<fx_effect_shader> m_dwellIndicator;
    bool m_deformationCompiled = false;
    bool m_persistentReferenced = false;
    bool m_inPlaceReferenced = false;
    bool m_cursorActive = false;
    unsigned m_retainedPersistent = 0;
    unsigned m_retainedInPlace = 0;
    unsigned m_retainedLight = 0;
    const wlr_output* m_pointerWlrOutput = nullptr; // under the pointer at the last forward
    bool m_pointerVisible = false;
    EffectLedger m_ledger;
    std::map<const DesktopOutput*, LiveEffectUniforms> m_liveUniforms;
    EffectAudio m_audio{}; // bands and availability
    mutable uint64_t m_clockEpochMsec = 0;
    mutable bool m_clockEpochSet = false;
  };

  // Seconds elapsed from `epochMsec` to `nowMsec`, computed in double precision so the result keeps
  // sub-millisecond resolution long after the raw millisecond count exceeds a float's exact range.
  inline float effectClockSeconds(uint64_t nowMsec, uint64_t epochMsec) {
    return static_cast<float>(static_cast<double>(nowMsec - epochMsec) / 1000.0);
  }

} // namespace umbriel
