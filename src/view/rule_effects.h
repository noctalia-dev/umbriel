#pragma once

#include "config/rules.h"

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  class AnimationClock;
  class ClientFrames;
  class DesktopOutput;
  class DesktopOutputs;
  class EffectRegistry;
  class Overview;
  class StateEvents;
  class View;
  struct ResolvedWindowRule;
  struct ViewServices;
  struct ViewSessionHooks;
  enum class EffectKind : uint8_t;

  // Applies the resolved rules to everything a rule can change on a mapped window, and remembers the state it did so
  // for.
  class RuleEffects {
  public:
    RuleEffects(View& view, const ViewServices& services);
    ~RuleEffects();

    RuleEffects(const RuleEffects&) = delete;
    RuleEffects& operator=(const RuleEffects&) = delete;

    bool effectSelectionPending() const { return m_effectSelectionIdle != nullptr; }
    void refreshEffectSelection();
    // A `background_render` rule applies: while hidden, the window stays unsuspended and gets frame callbacks at its
    // output's refresh rate.
    bool backgroundRender() const { return m_backgroundRender; }
    // Re-applies dynamic effects after a float, pin, scratchpad, or alone transition, because those states select
    // rules. A transition that also moved focus has already refreshed them, so this is a no-op there. Also keeps the
    // minimized state and the client's minimize capability in line with the new state. `present` as in apply().
    void refreshState(bool present = true);
    // `present` redraws the window at its layout slot; a caller about to arrange passes false, so that the motion
    // starts from the box on screen.
    void apply(bool present = true);
    void windowUnmapped();
    void refreshStartup();

  private:
    static void onEffectSelectionIdle(void* data);
    void cancelEffectSelection();
    void selectEffect(EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected);
    void applyEffects(const ResolvedWindowRule& rule);

    View& m_view;
    const DesktopOutputs& m_outputs;
    AnimationClock& m_clock;
    const EffectRegistry& m_effectRegistry;
    StateEvents& m_events;
    Overview& m_overview;
    ClientFrames& m_frames;
    wl_event_loop* m_loop;
    const ViewSessionHooks& m_hooks;

    // The state apply() last applied effects for. Any caller of WindowRules::resolved() refreshes its cache, so only
    // this tells a transition whether the effects on screen still match the window's state.
    WindowRuleState m_appliedState;
    DesktopOutput* m_appliedOutput = nullptr;
    wl_event_source* m_effectSelectionIdle = nullptr;
    bool m_backgroundRender = false;
    bool m_allowShortcutsInhibit = true;
  };

} // namespace umbriel
