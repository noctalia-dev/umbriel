#pragma once

#include "scene/effect_selection.h"

#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class Output;
  class Server;
  class View;

  // Which preset every window, output and cursor slot runs. The slots stay with their windows and outputs; this holds
  // the session's cursor slot and the pools' shared state.
  class EffectSelections {
  public:
    explicit EffectSelections(Server& server) : m_server(server) {}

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
    void resolveOutput(Output& output);
    void resolveCursor();
    // Drops overrides the new configuration lacks and resolves every output and the cursor again.
    void reconcile();
    EffectSlotActionResult apply(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument);

  private:
    Server& m_server;
    EffectSelection m_policy;
    EffectSlot m_cursor;
  };

} // namespace umbriel
