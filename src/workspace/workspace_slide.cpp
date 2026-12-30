#include "workspace/workspace_slide.h"

#include "config/store.h"
#include "core/easing.h"
#include "core/log.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/update_batch.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_context.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");
  } // namespace

  void WorkspaceSlide::beginReveal() {
    if (config().animation.workspaces.style != WorkspaceAnimationStyle::Reveal) {
      return;
    }
    auto& registry = m_context.scene.effects;
    if (auto* shader = registry.lifecycleEffect(AnimationEvent::Workspaces)) {
      m_reveal = fx_effect_shader_ref(shader);
      m_transition = beginAnimationTransition();
      if (const auto* preset = registry.animationPreset(AnimationEvent::Workspaces)) {
        m_revealPreset = *preset;
      }
    }
  }

  Workspace* WorkspaceSlide::revealIncoming(double progress) const {
    Workspace* incoming = progress < 0 ? m_previous : m_next;
    return progress == 0 && incoming == nullptr ? m_previous : incoming;
  }

  wlr_scene_node* WorkspaceSlide::revealRoot(bool incoming) const {
    auto* workspace = incoming ? revealIncoming(m_progress) : m_base;
    return revealing() && workspace != nullptr ? &workspace->tileShadowLayer()->node.parent->node : nullptr;
  }

  void WorkspaceSlide::refreshReveal() {
    if (m_reveal == nullptr) {
      return;
    }
    const auto& animation = config().animation;
    if (!animation.enabled
        || !animation.workspaces.enabled
        || animation.workspaces.style != WorkspaceAnimationStyle::Reveal) {
      finish();
      return;
    }
    const double progress = m_progress;
    Workspace* incoming = revealIncoming(progress);
    const float axis = incoming == m_previous ? -1.0F : 1.0F;
    for (Workspace* workspace : {m_base, m_previous, m_next}) {
      if (workspace == nullptr) {
        continue;
      }
      for (auto* tree : {workspace->tileShadowLayer()->node.parent, workspace->fullscreenTree()}) {
        fx_animation_parameters parameters{};
        parameters.progress = static_cast<float>(std::clamp(std::abs(progress), 0.0, 1.0));
        parameters.linear_progress = parameters.progress;
        parameters.direction = workspace == m_base ? -1.0F : 1.0F;
        parameters.transition_id = m_transition.id;
        std::ranges::copy(m_transition.seed, parameters.random_seed);
        if (m_revealPreset) {
          auto& registry = m_context.scene.effects;
          registry.fillTimeUniforms(parameters, registry.clockSeconds(), *m_revealPreset, m_reveal);
        }
        if (auto* direction = fx_parameters_add_uniform(&parameters, "umbriel_workspace_axis", FX_UNIFORM_VEC2, 1)) {
          direction->floats[0] = m_group.workspaceAxis() == WorkspaceAxis::Horizontal ? axis : 0.0F;
          direction->floats[1] = m_group.workspaceAxis() == WorkspaceAxis::Vertical ? axis : 0.0F;
        }
        wlr_scene_node_set_animation(&tree->node, FX_SLOT_WORKSPACES, m_reveal, &parameters);
        if (!wlr_scene_node_set_animation_isolation(&tree->node, FX_SLOT_WORKSPACES, workspace)) {
          abandonReveal();
          return;
        }
      }
    }
  }

  void WorkspaceSlide::cancelReveal() {
    if (m_reveal != nullptr) {
      finish();
    }
  }

  void WorkspaceSlide::abandonReveal() {
    if (m_reveal != nullptr) {
      for (Workspace* workspace : {m_base, m_previous, m_next}) {
        if (workspace != nullptr) {
          wlr_scene_node_set_animation(
              &workspace->tileShadowLayer()->node.parent->node, FX_SLOT_WORKSPACES, nullptr, nullptr
          );
          wlr_scene_node_set_animation(&workspace->fullscreenTree()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
        }
      }
      fx_effect_shader_unref(m_reveal);
      m_reveal = nullptr;
      m_revealPreset.reset();
      apply(m_progress);
    }
  }

  void WorkspaceSlide::finish() {
    const SceneUpdateBatch batch(m_group.output()->viewRoot()->node);
    abandonReveal();
    m_animation.snap(0.0);
    if (m_base != nullptr) {
      m_base->transition().end();
    }
    if (m_previous != nullptr) {
      m_previous->transition().end();
    }
    if (m_next != nullptr) {
      m_next->transition().end();
    }
    if (m_group.active() != nullptr && m_group.active()->transition().active()) {
      m_group.active()->transition().end();
    }
    m_base = nullptr;
    m_previous = nullptr;
    m_next = nullptr;
    m_extent = 0;
    m_progress = 0;
    m_transition = {};
  }

  double WorkspaceSlide::stepExtent() const {
    wlr_box box{};
    wlr_output_layout_get_box(m_context.scene.outputs.layout(), m_group.output()->wlr(), &box);
    return m_group.workspaceAxis() == WorkspaceAxis::Horizontal ? box.width : box.height;
  }

  bool WorkspaceSlide::begin(bool includePrevious, bool includeNext, bool skipEmpty) {
    if (m_group.active() == nullptr) {
      return false;
    }
    const double extent = stepExtent();
    if (extent <= 0) {
      return false;
    }
    // A workspace swipe on a scratchpad's output takes the scratchpad away, as a workspace switch does.
    if (ScratchpadManager& scratchpads = m_context.desktop.scratchpads;
        !scratchpads.pads().stickyOn(m_group.output())) {
      scratchpads.dismissOn(m_group.output());
    }
    const auto neighbour = [&](int step) -> Workspace* {
      Workspace* candidate = m_group.active();
      do {
        candidate = m_group.workspaceAt(candidate->index() + static_cast<size_t>(step));
      } while (candidate != nullptr && skipEmpty && !candidate->hasViews());
      return candidate;
    };
    Workspace* previous = includePrevious ? neighbour(-1) : nullptr;
    Workspace* next = includeNext ? neighbour(1) : nullptr;
    // A settle still running between neighbours is heading for a whole step, so where it is on screen minus that step
    // is where it sits relative to the workspace that is now active. A gesture that starts now carries on from there
    // rather than snapping the slide to the end of the animation first. A settle from a workspace that is not one of
    // the new slide's neighbours has something on screen the gesture cannot show, so that one snaps.
    const bool carry = m_base != nullptr && (m_base == m_group.active() || m_base == previous || m_base == next);
    const double start = carry ? m_animation.current() - m_animation.target() : 0.0;
    const SceneUpdateBatch batch(m_group.output()->viewRoot()->node);
    finish();
    m_base = m_group.active();
    beginReveal();
    m_extent = extent;
    m_progress = start;
    m_previous = previous;
    m_next = next;
    m_base->transition().begin();
    if (m_previous != nullptr) {
      m_previous->transition().begin();
      m_previous->transition().showViews();
      m_previous->arrange(false);
    }
    if (m_next != nullptr) {
      m_next->transition().begin();
      m_next->transition().showViews();
      m_next->arrange(false);
    }
    apply(start);
    return true;
  }

  void WorkspaceSlide::apply(double progress) {
    m_progress = progress;
    const double extent = m_extent;
    // Increasing workspace index moves outgoing content toward negative coordinates
    // on the group's axis; the other coordinate stays at rest.
    const bool horizontal = m_group.workspaceAxis() == WorkspaceAxis::Horizontal;
    const Workspace* incoming = m_reveal != nullptr ? revealIncoming(progress) : nullptr;
    const auto offset = [&](Workspace* workspace, double displacement) {
      if (m_reveal != nullptr && (workspace == m_base || workspace == incoming)) {
        displacement = 0.0;
      }
      workspace->transition().setOffset(horizontal ? displacement : 0.0, horizontal ? 0.0 : displacement);
    };
    const SceneUpdateBatch batch(m_group.output()->viewRoot()->node);
    offset(m_base, -progress * extent);
    if (m_next != nullptr) {
      offset(m_next, (1.0 - progress) * extent);
    }
    if (m_previous != nullptr) {
      offset(m_previous, (-1.0 - progress) * extent);
    }
    wlr_output_schedule_frame(m_group.output()->wlr());
  }

  void WorkspaceSlide::settle(int delta, double velocity) {
    Workspace* target = nullptr;
    if (delta < 0) {
      target = m_previous;
    } else if (delta > 0) {
      target = m_next;
    }
    if (target == nullptr) {
      delta = 0;
      target = m_base;
    }
    if (target != m_group.active()) {
      Workspace* leaving = m_group.active();
      m_group.replaceActive(*target);
      leaving->transition().showViews();
      if (Workspace* unused = delta > 0 ? m_previous : m_next; unused != nullptr) {
        unused->transition().end();
      }
    }
    kLog.debug("slide workspace {} → {} on {}", m_base->name(), target->name(), m_group.output()->wlr()->name);
    const auto& animation = config().animation;
    const auto& workspaces = animation.workspaces;
    if (!animation.enabled || !workspaces.enabled) {
      m_animation.snap(delta);
      apply(delta);
      finish();
      m_group.reconcileDynamic();
      return;
    }
    m_animation.snap(m_progress);
    if (workspaces.curve.easing == Easing::Spring) {
      // A spring carries the release speed, so the slide keeps moving the way the fingers were instead of stopping
      // dead at the release and starting over from rest.
      m_animation.settleSpring(static_cast<double>(delta), workspaces.curve.spring, velocity);
    } else {
      m_animation.retarget(static_cast<double>(delta), workspaces.durationMs, workspaces.curve);
    }
    wlr_output_schedule_frame(m_group.output()->wlr());
  }

  bool WorkspaceSlide::switchTo(Workspace& target) {
    const double extent = stepExtent();
    if (extent <= 0) {
      return false;
    }
    const int sign = target.index() > m_group.active()->index() ? 1 : -1;
    m_base = m_group.active();
    beginReveal();
    m_extent = extent;
    m_progress = 0;
    (sign > 0 ? m_next : m_previous) = &target;
    m_base->transition().begin();
    target.transition().begin();
    apply(0.0);
    settle(sign);
    return true;
  }

  bool WorkspaceSlide::tick(double nowMsec) {
    const bool ticked = m_animation.tick(nowMsec);
    DesktopOutput* output = m_group.output();
    if (ticked && m_animation.animating() && m_animation.curve().easing == Easing::Spring) {
      // One step is `extent` logical pixels, so a spring that can no longer move a physical pixel has landed: end it
      // now rather than letting it creep at amplitudes the pixel grid rounds away.
      static_cast<void>(m_animation.finishSpringTail(m_extent * output->wlr()->scale));
    }
    if (config().animation.workspaces.style == WorkspaceAnimationStyle::Slide) {
      m_context.scene.effects.bindAnimation(&output->viewRoot()->node, AnimationEvent::Workspaces, m_animation);
    } else {
      wlr_scene_node_set_animation(&output->viewRoot()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
    }
    if (!ticked) {
      return false;
    }
    apply(m_animation.current());
    if (m_animation.animating()) {
      return true;
    }
    finish();
    m_group.reconcileDynamic();
    return false;
  }

} // namespace umbriel
