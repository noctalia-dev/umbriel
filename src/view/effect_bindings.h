#pragma once

#include "view/effects.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

struct wl_event_loop;
struct wl_event_source;
struct wlr_scene_blur;
struct wlr_scene_node;
struct wlr_scene_tree;

namespace umbriel {

  class AnimationClock;
  class DesktopOutput;
  class EffectRegistry;
  class StateEvents;
  class View;
  struct ResolvedWindowRule;

  // Binds shader effects to a window's scene nodes: the animation in each slot, the persistent effects its rules
  // select, and the crossfade that hides a resize's old buffer.
  class EffectBindings {
  public:
    EffectBindings(
        View& view, AnimationClock& clock, EffectRegistry& effects, StateEvents& events, wl_event_loop* loop,
        const std::function<void(EffectSlot&, EffectKind, bool active)>& resolveEffect
    );
    ~EffectBindings();

    EffectBindings(const EffectBindings&) = delete;
    EffectBindings& operator=(const EffectBindings&) = delete;

    // Selects what the window's slots run. A change that turns up while a frame is built waits for an idle source.
    void followRule(const ResolvedWindowRule& rule);
    void refreshSelection();
    bool selectionPending() const { return m_selectionIdle != nullptr; }
    // Refreshes the animation and persistent effect slots on the view's own trees.
    void sync();
    // The same on an overview card's nodes, gated by `gate` and driven by `output`. Null nodes are skipped.
    struct Targets {
      wlr_scene_tree* target = nullptr;
      wlr_scene_node* border = nullptr;
      wlr_scene_node* surface = nullptr;
      wlr_scene_blur* backdrop = nullptr;
      wlr_scene_blur* titleBarBackdrop = nullptr;
      const BorderEffectGate* gate = nullptr;
      DesktopOutput* output = nullptr;
      float scale = 1.0F;
    };
    void syncCard(const Targets& card);
    ViewEffects& effects() { return m_effects; }
    const ViewEffects& effects() const { return m_effects; }
    EffectSlot& slot(EffectKind kind) { return m_effects.slot(kind); }
    const EffectSlot& slot(EffectKind kind) const { return m_effects.slot(kind); }
    // Padding of this window's border preset, 0 without one.
    int borderPadding() const { return m_effects.borderPadding(); }
    // Arm the resize crossfade transition while the pre-resize frame is still on screen.
    void beginResizeCrossfade();
    void dropResizeCrossfade();
    void windowMapped();
    // Clears what the slots hold. A closing window calls this once its snapshot has copied them.
    void releaseSurface();
    void releaseWindowSlots();
    // Forgets every selection. True when an action had made one of them.
    bool releaseSelections();
    // Hide live rendering during a layout redraw hold while a held snapshot covers this view, preventing
    // semi-transparent surfaces from double-compositing. Keeps the frame node enabled so frame callbacks still flow.
    void setHeldSnapshotMasking(bool masked);
    bool crossfadeBound() const { return m_crossfadeBound; }
    bool heldSnapshotMasked() const { return m_heldSnapshotMasked; }

  private:
    static void onSelectionIdle(void* data);
    void cancelSelection();
    void select(EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected);
    void bind(const Targets& targets, bool ownTrees);

    View& m_view;
    AnimationClock& m_clock;
    EffectRegistry& m_effectRegistry;
    StateEvents& m_events;
    wl_event_loop* m_loop;
    const std::function<void(EffectSlot&, EffectKind, bool active)>& m_resolveEffect;

    ViewEffects m_effects;
    wl_event_source* m_selectionIdle = nullptr;
    bool m_crossfadeBound = false;     // the surface tree carries FX_SLOT_WINDOWS_RESIZE
    bool m_heldSnapshotMasked = false; // live content/chrome hidden while a held snapshot covers this view
    std::optional<double> m_crossfadeStartMsec;
    uint64_t m_crossfadeTransitionId = 0;
  };

} // namespace umbriel
