#pragma once

#include "config/effects.h"
#include "core/animated_value.h"
#include "core/animation_transition.h"

#include <optional>

struct fx_effect_shader;
struct wlr_scene_node;

namespace umbriel {

  class DesktopOutputs;
  class EffectRegistry;
  class ScratchpadManager;
  class Workspace;
  class WorkspaceGroup;

  // The passage between neighbouring workspaces of one output, sliding or revealing, carried by a gesture or by its
  // own animation.
  class WorkspaceSlide {
  public:
    WorkspaceSlide(
        WorkspaceGroup& group, const DesktopOutputs& outputs, EffectRegistry& effects, ScratchpadManager& scratchpads
    )
        : m_group(group), m_outputs(outputs), m_effects(effects), m_scratchpads(scratchpads) {}

    WorkspaceSlide(const WorkspaceSlide&) = delete;
    WorkspaceSlide& operator=(const WorkspaceSlide&) = delete;

    bool active() const { return m_base != nullptr; }
    bool animating() const { return m_animation.animating(); }
    // Where it sits between its steps right now. A gesture that starts mid-settle picks the slide up here instead of
    // snapping it to an end first.
    double progress() const { return m_base != nullptr ? m_progress : 0.0; }
    Workspace* previous() const { return m_previous; }
    Workspace* next() const { return m_next; }

    // Opens a gesture's slide around the active workspace. False when the output shows none.
    bool begin(bool includePrevious, bool includeNext, bool skipEmpty = false);
    void apply(double progress);
    // Settle onto `delta` steps from the base. `velocity` is what the gesture still had when it was released, in steps
    // per second, and starts the settle from that speed instead of from rest; callers that are not a gesture pass 0.
    void settle(int delta, double velocity = 0);
    // Runs the whole passage from the active workspace to `target`. False when the output has no extent to cross.
    bool switchTo(Workspace& target);
    void finish();
    // Advances the settle; true while it is still running.
    bool tick(double nowMsec);

    bool revealing() const { return m_reveal != nullptr; }
    // Refresh the native pair bindings and shader inputs before output composition.
    void refreshReveal();
    wlr_scene_node* revealRoot(bool incoming) const;
    // Carries on as a plain slide.
    void abandonReveal();
    void cancelReveal();

  private:
    void beginReveal();
    // The workspace a reveal at `progress` shows coming in; the previous one when progress is held at the base.
    Workspace* revealIncoming(double progress) const;
    // How far one step travels, 0 while the output is off the layout.
    double stepExtent() const;

    WorkspaceGroup& m_group;
    const DesktopOutputs& m_outputs;
    EffectRegistry& m_effects;
    ScratchpadManager& m_scratchpads;
    AnimatedValue m_animation;
    Workspace* m_base = nullptr;
    Workspace* m_previous = nullptr;
    Workspace* m_next = nullptr;
    double m_extent = 0;
    double m_progress = 0;
    fx_effect_shader* m_reveal = nullptr;
    std::optional<EffectPreset> m_revealPreset;
    AnimationTransition m_transition{};
  };

} // namespace umbriel
