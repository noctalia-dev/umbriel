#pragma once

#include "config/rules.h"

#include <functional>

namespace umbriel {

  class AnimationClock;
  class ClientFrames;
  class DesktopOutput;
  class DesktopOutputs;
  class Overview;
  class View;
  struct ResolvedWindowRule;

  // Applies the resolved rules to everything a rule can change on a mapped window, and remembers the state it did so
  // for.
  class RuleEffects {
  public:
    RuleEffects(
        View& view, const DesktopOutputs& outputs, AnimationClock& clock, Overview& overview, ClientFrames& frames,
        const std::function<void()>& shortcutsInhibitChanged
    );

    RuleEffects(const RuleEffects&) = delete;
    RuleEffects& operator=(const RuleEffects&) = delete;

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
    void applyEffects(const ResolvedWindowRule& rule);

    View& m_view;
    const DesktopOutputs& m_outputs;
    AnimationClock& m_clock;
    Overview& m_overview;
    ClientFrames& m_frames;
    const std::function<void()>& m_shortcutsInhibitChanged;

    // The state apply() last applied effects for. Any caller of WindowRules::resolved() refreshes its cache, so only
    // this tells a transition whether the effects on screen still match the window's state.
    WindowRuleState m_appliedState;
    DesktopOutput* m_appliedOutput = nullptr;
    bool m_backgroundRender = false;
    bool m_allowShortcutsInhibit = true;
  };

} // namespace umbriel
