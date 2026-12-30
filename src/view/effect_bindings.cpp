#include "view/effect_bindings.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/animation_transition.h"
#include "core/log.h"
#include "core/state_events.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/output_effects.h"
#include "scene/ssd_frame.h"
#include "view/animation_rules.h"
#include "view/popup.h"
#include "view/rule_effects.h"
#include "view/surface_content.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "wlr.h"
#include "workspace/workspace.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  EffectBindings::EffectBindings(
      View& view, AnimationClock& clock, EffectRegistry& effects, StateEvents& events, wl_event_loop* loop,
      const std::function<void(EffectSlot&, EffectKind, bool active)>& resolveEffect
  )
      : m_view(view), m_clock(clock), m_effectRegistry(effects), m_events(events), m_loop(loop),
        m_resolveEffect(resolveEffect), m_effects(effects) {}

  EffectBindings::~EffectBindings() { cancelSelection(); }

  void EffectBindings::cancelSelection() {
    if (m_selectionIdle != nullptr) {
      wl_event_source_remove(m_selectionIdle);
      m_selectionIdle = nullptr;
    }
  }

  void EffectBindings::followRule(const ResolvedWindowRule& rule) {
    if (!m_effectRegistry.buildingFrame()) {
      cancelSelection();
    }
    select(EffectKind::Border, config().effects.border, rule.borderEffect);
    select(EffectKind::Window, config().effects.window, rule.windowEffect);
    select(EffectKind::Backdrop, config().effects.backdrop, rule.backdropEffect);
  }

  void EffectBindings::refreshSelection() {
    m_view.ruleEffects().apply();
    m_view.scheduleFrame();
    m_events.changed(StateEvent::Windows);
  }

  void EffectBindings::onSelectionIdle(void* data) {
    auto* self = static_cast<EffectBindings*>(data);
    self->m_selectionIdle = nullptr;
    if (self->m_view.mapped()) {
      self->refreshSelection();
    }
  }

  void
  EffectBindings::select(EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected) {
    EffectSlot& slot = m_effects.slot(kind);
    const std::string& selector = selected ? *selected : fallback;
    const auto source = selected ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    const bool frame = m_effectRegistry.buildingFrame();
    if (frame) {
      if (slot.configuredSelector == selector && slot.configuredSource == source) {
        return;
      }
      if ((!selector.empty() && selector != kEffectOff) || !slot.name.empty() || !slot.pool.empty()) {
        if (m_selectionIdle == nullptr) {
          m_selectionIdle = wl_event_loop_add_idle(m_loop, onSelectionIdle, this);
          if (m_selectionIdle == nullptr) {
            kLog.error("failed to defer effect selection after a frame-time rule change");
          }
        }
        return;
      }
      // Empty/off selectors need no allocation policy or idle source.
    }
    const auto before = std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed);
    slot.configuredSelector = selector;
    slot.configuredSource = source;
    if (!frame) {
      m_resolveEffect(slot, kind, m_view.mapped());
    }
    if (m_view.mapped() && before != std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed)) {
      m_view.scheduleFrame();
      m_events.changed(StateEvent::Windows);
    }
  }

  void EffectBindings::beginResizeCrossfade() {
    m_crossfadeStartMsec.reset();
    if (m_effectRegistry.resizeCrossfadeShader() == nullptr) {
      m_crossfadeTransitionId = 0;
      return;
    }
    m_crossfadeTransitionId = nextAnimationTransitionId();
  }

  void EffectBindings::dropResizeCrossfade() {
    m_crossfadeTransitionId = 0;
    m_crossfadeStartMsec.reset();
  }

  void EffectBindings::windowMapped() {
    m_effects.resetSlots();
    m_heldSnapshotMasked = false;
  }

  void EffectBindings::releaseSurface() {
    wlr_scene_node_clear_animations(&m_view.contentTree()->node);
    if (m_crossfadeBound) {
      if (wlr_scene_node* surfaceNode = m_view.surfaceNode()) {
        wlr_scene_node_set_animation_output_clip(surfaceNode, nullptr);
        wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
      }
      m_crossfadeBound = false;
      dropResizeCrossfade();
    }
    m_heldSnapshotMasked = false;
    m_view.drag().slotCleared();
  }

  void EffectBindings::releaseWindowSlots() {
    if (!m_effects.needsSurface()) {
      return;
    }
    clearWindowEffectSlots(m_view.surfaceNode());
    if (wlr_scene_tree* tree = m_view.capture().tree()) {
      clearWindowEffectSlots(surfaceTreeNode(tree, m_view.role().surface()));
    }
  }

  bool EffectBindings::releaseSelections() {
    const bool runtime = std::ranges::any_of(kViewEffectKinds, [this](EffectKind kind) {
      return m_effects.slot(kind).runtimeSelector.has_value();
    });
    cancelSelection();
    m_effects.resetSlots();
    return runtime;
  }

  void EffectBindings::setHeldSnapshotMasking(bool masked) {
    if (m_heldSnapshotMasked == masked) {
      return;
    }
    m_heldSnapshotMasked = masked;
    m_view.opacity().apply();
    if (wlr_scene_node* surfaceNode = m_view.surfaceNode()) {
      const wlr_box empty{};
      wlr_scene_node_set_animation_output_clip(surfaceNode, masked && m_crossfadeBound ? &empty : nullptr);
    }
  }

  void EffectBindings::sync() {
    const ViewDecoration& decoration = m_view.chrome().decoration();
    bind(
        {
            .target = m_view.contentTree(),
            .border = decoration.borderTree() != nullptr ? &decoration.borderTree()->node : nullptr,
            .backdrop = decoration.blurNode(),
            .titleBarBackdrop =
                m_view.chrome().ssdFrame() != nullptr ? m_view.chrome().ssdFrame()->blurNode() : nullptr,
        },
        true
    );
  }

  void EffectBindings::syncCard(const Targets& card) { bind(card, false); }

  void EffectBindings::bind(const Targets& targets, bool ownTrees) {
    wlr_scene_tree* const target = targets.target;
    wlr_scene_node* const border = targets.border;
    wlr_scene_node* surface = targets.surface;
    // A fade that has finished no longer owns its event: the view goes back to the slot its membership chooses, so a
    // later opening or pad fade binds its own program. The binding below then clears the slot the override used.
    m_view.fade().leaveScratchpadSlot();
    if (!m_view.mapped()) {
      wlr_scene_node_clear_animations(&target->node);
      if (ownTrees) {
        if (m_crossfadeBound) {
          if (wlr_scene_node* surfaceNode = m_view.surfaceNode()) {
            wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
          }
        }
        m_view.drag().slotCleared();
        m_crossfadeBound = false;
        dropResizeCrossfade();
      }
      if (border != nullptr) {
        wlr_scene_node_clear_animations(border);
      }
      m_effects.detach();
      return;
    }
    // Resizes and reflow bind the windows_move slot too, so a window whose own windows_move is off clears its effect.
    static const std::string kNoEffect;
    const bool moveEnabled =
        m_view.rules().resolved().animationWindowsMoveEnabled.value_or(config().animation.windowsMove.enabled);
    const std::string* moveEffect =
        moveEnabled ? ruledEffect(m_view.rules().resolved(), AnimationEvent::WindowsMove) : &kNoEffect;
    const std::string* dimEffect = ruledEffect(m_view.rules().resolved(), AnimationEvent::DimUnfocused);
    const std::string* inEffect = m_view.fade().event() == AnimationEvent::Scratchpad
        ? nullptr
        : ruledEffect(m_view.rules().resolved(), AnimationEvent::WindowsIn);
    const std::string* borderEffectOverride = ruledEffect(m_view.rules().resolved(), AnimationEvent::Border);
    const bool inBuiltinFade = m_view.fade().event() != AnimationEvent::Scratchpad && m_view.fade().builtinFade();
    if (m_view.motion().posX().animating()
        || m_view.motion().posY().animating()
        || m_view.presentation().size().animating()) {
      const auto& movement = m_view.motion().posX().animating()
          ? m_view.motion().posX()
          : (m_view.motion().posY().animating() ? m_view.motion().posY() : m_view.presentation().size().animation());
      m_effectRegistry.bindAnimation(&target->node, AnimationEvent::WindowsMove, movement, 0.0F, moveEffect);
    } else if (
        const AnimatedValue* motion = m_view.presentation().layoutMotion() && m_view.ownWorkspace() != nullptr
            ? m_view.ownWorkspace()->reflow().progress()
            : nullptr;
        motion != nullptr
    ) {
      m_effectRegistry.bindAnimation(
          &target->node, AnimationEvent::WindowsMove, *motion, m_view.presentation().layoutMotionDirection(), moveEffect
      );
    } else {
      m_effectRegistry.bindAnimation(
          &target->node, AnimationEvent::WindowsMove, m_view.presentation().size().animation(), 0.0F, moveEffect
      );
    }
    // Crossfade the frozen pre-resize client surface into the resized live surface over a fixed short duration,
    // independent of the resize curve or duration so slow animations never ghost. Attaching to the surface tree
    // (not the content tree) leaves borders and the SSD title bar sharp and unstretched at the live frame size.
    if (ownTrees) {
      constexpr int kResizeCrossfadeMs = 60;
      wlr_scene_node* surfaceNode = m_view.surfaceNode();
      fx_effect_shader* resizeShader = m_effectRegistry.resizeCrossfadeShader();
      const bool layoutWaiting = m_view.presentation().layoutMotion()
          && m_view.ownWorkspace() != nullptr
          && m_view.ownWorkspace()->reflow().waiting();
      const bool layoutResizeActive = m_view.presentation().layoutMotion()
          && m_view.ownWorkspace() != nullptr
          && (layoutWaiting || m_view.ownWorkspace()->reflow().resizing());
      const bool floatingResizeActive = m_view.presentation().size().animating() && !m_view.fade().insetActive();
      const bool crossfadeActive = surfaceNode != nullptr
          && resizeShader != nullptr
          && m_crossfadeTransitionId != 0
          && !m_view.presentation().presentsCommittedSize()
          && (layoutResizeActive || floatingResizeActive);
      float crossfade = 1.0F;
      if (crossfadeActive) {
        if (layoutWaiting) {
          crossfade = 0.0F;
        } else {
          const auto now = static_cast<double>(m_clock.nowMsec());
          if (!m_crossfadeStartMsec) {
            m_crossfadeStartMsec = now;
          }
          const int durationMs = std::min(kResizeCrossfadeMs, std::max(1, config().animation.windowsResize.durationMs));
          crossfade = static_cast<float>(std::max(0.0, now - *m_crossfadeStartMsec) / durationMs);
        }
      }
      if (crossfadeActive && crossfade < 1.0F) {
        fx_animation_parameters parameters{};
        parameters.progress = crossfade;
        parameters.linear_progress = crossfade;
        parameters.direction = 1.0F;
        parameters.transition_id = m_crossfadeTransitionId;
        parameters.freeze_history = true;
        wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, resizeShader, &parameters);
        const wlr_box empty{};
        wlr_scene_node_set_animation_output_clip(surfaceNode, m_heldSnapshotMasked ? &empty : nullptr);
        if (!m_crossfadeBound) {
          m_crossfadeBound = true;
          m_view.opacity().apply();
        }
      } else if (m_crossfadeBound) {
        if (surfaceNode != nullptr) {
          wlr_scene_node_set_animation_output_clip(surfaceNode, nullptr);
          wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
        }
        m_crossfadeBound = false;
        dropResizeCrossfade();
        m_view.opacity().apply();
      }
    }
    // Only the view's own content tree deforms; overview cards stay rigid.
    if (ownTrees) {
      m_view.drag().syncSlot();
    }
    m_effectRegistry.bindAnimation(
        &target->node, AnimationEvent::DimUnfocused, m_view.focusChrome().dim(), 0.0F, dimEffect
    );
    const AnimationEvent fade = m_view.fade().event();
    if (m_view.fade().minimizeFading()) {
      // Minimize owns the lifecycle slot until the window reaches its destination.
      fx_effect_shader* shader =
          ownTrees && m_view.fade().usesMinimizeTarget() ? m_effectRegistry.minimizeTaperShader() : nullptr;
      fx_animation_parameters parameters{};
      if (shader != nullptr) {
        parameters.transition_id = m_view.fade().value().transitionId();
        parameters.direction = m_view.fade().minimizeHorizontally() ? -1.0F : 1.0F;
        if (fx_uniform* edges = fx_parameters_add_uniform(&parameters, "umbriel_minimize_edges", FX_UNIFORM_VEC4, 1)) {
          std::ranges::copy(m_view.fade().minimizeEdges(), edges->floats);
        }
      }
      wlr_scene_node_set_animation(&target->node, static_cast<unsigned>(fade), shader, shader ? &parameters : nullptr);
    } else {
      m_effectRegistry.bindAnimation(&target->node, fade, m_view.fade().value(), 0.0F, inEffect, inBuiltinFade);
    }
    wlr_scene_node_set_animation(
        &target->node,
        static_cast<unsigned>(
            fade == AnimationEvent::Scratchpad ? AnimationEvent::WindowsIn : AnimationEvent::Scratchpad
        ),
        nullptr, nullptr
    );
    m_effectRegistry.bindAnimation(
        border, AnimationEvent::Border, m_view.focusChrome().innerColor(),
        m_view.focusChrome().focused() ? 1.0F : -1.0F, borderEffectOverride
    );
    // Persistent effects. With none configured this costs one string check per slot and never reads the clock.
    if (m_effects.configured() || m_effects.needsSurface()) {
      wlr_scene_node* captureSurface = nullptr;
      if (ownTrees && m_effects.needsSurface()) {
        surface = m_view.surfaceNode();
        captureSurface = m_view.capture().tree() != nullptr
            ? surfaceTreeNode(m_view.capture().tree(), m_view.role().surface())
            : nullptr;
      }
      const BorderEffectGate ownGate{
          .focused = m_view.focusChrome().focused(),
          .allowUnfocused = m_view.rules().borderUnfocused(),
          .decorated = m_view.chrome().decorated(),
          .urgent = m_view.activation().urgent(),
          .fullscreen = m_view.role().scheduledFullscreen(),
      };
      DesktopOutput* output = targets.output != nullptr ? targets.output : m_view.currentOutput();
      const std::array backdrops{
          targets.backdrop != nullptr ? &targets.backdrop->node : nullptr,
          targets.titleBarBackdrop != nullptr ? &targets.titleBarBackdrop->node : nullptr,
      };
      std::vector<wlr_scene_node*> popupBackdrops;
      if (ownTrees
          && !m_effects.backdropName().empty()
          && m_view.role().toplevel() != nullptr
          && !wl_list_empty(&m_view.role().toplevel()->base->popups)) {
        popupBackdrops.assign(backdrops.begin(), backdrops.end());
        m_view.role().forEachPopupSurface(
            [](wlr_surface* surface, int, int, void* data) {
              const Popup* popup = Popup::fromSurface(surface);
              if (popup != nullptr && popup->blurNode() != nullptr) {
                static_cast<std::vector<wlr_scene_node*>*>(data)->push_back(&popup->blurNode()->node);
              }
            },
            &popupBackdrops
        );
      }
      m_effects.apply({
          .surface = surface,
          .border = border,
          .backdrops = popupBackdrops.empty() ? std::span<wlr_scene_node* const>(backdrops)
                                              : std::span<wlr_scene_node* const>(popupBackdrops),
          .captureSurface = captureSurface,
          .gate = targets.gate != nullptr ? *targets.gate : ownGate,
          .scale = targets.scale,
          .seconds = m_effects.configured() && output != nullptr ? output->effects().seconds() : 0.0F,
#ifdef UMBRIEL_HARNESS
          .clockAdvancing = !m_clock.frozen(),
#endif
          .output = output,
          .outputBox = output != nullptr ? output->layoutBox() : wlr_box{},
      });
    }
  }

} // namespace umbriel
