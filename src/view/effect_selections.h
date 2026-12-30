#pragma once

#include "scene/effect_selection.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct wlr_output;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class EffectRegistry;
  class StateEvents;
  class View;
  class ViewRegistry;

  // Which preset every window, output and cursor slot runs. The slots stay with their windows and outputs; this holds
  // the session's cursor slot and the pools' shared state.
  class EffectSelections {
  public:
    // `captured` tells whether a live capture reads an output as a whole, which effects.screen_cast follows.
    EffectSelections(
        const ViewRegistry& views, const DesktopOutputs& outputs, const EffectRegistry& programs,
        const StateEvents& events, std::function<bool(const wlr_output*)> captured
    );

    EffectSelections(const EffectSelections&) = delete;
    EffectSelections& operator=(const EffectSelections&) = delete;

    EffectSlot& cursorSlot() { return m_cursor; }
    const EffectSlot& cursorSlot() const { return m_cursor; }
    std::vector<std::string> runtimeSelectors() const;
    // How many live slots other than `excluded` hold each member of `pool`.
    EffectHoldCounts holdCounts(const EffectPool& pool, const EffectSlot* excluded = nullptr) const;
    // Mapped windows by id, so pool members are handed out in the same order every time.
    std::vector<View*> sortedViews() const;

    void resolve(EffectSlot& slot, EffectKind kind, bool active = true);
    void resolveOutput(DesktopOutput& output);
    void resolveCursor();
    // Drops overrides the new configuration lacks and resolves every output and the cursor again.
    void reconcile();
    EffectSlotActionResult apply(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument);

  private:
    const ViewRegistry& m_views;
    const DesktopOutputs& m_outputs;
    const EffectRegistry& m_programs;
    const StateEvents& m_events;
    std::function<bool(const wlr_output*)> m_captured;
    EffectSelection m_policy;
    EffectSlot m_cursor;
  };

} // namespace umbriel
