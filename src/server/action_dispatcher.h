#pragma once

#include "focus/desktop.h"

#include <functional>
#include <string>

namespace umbriel {

  class DesktopOutputs;
  struct Keybind;

  // The one place an action runs from, whether a bind, an IPC request or the overview asked for it.
  class ActionDispatcher {
  public:
    // Carries the action out. Same contract as run.
    using Handler = std::function<bool(const Keybind& bind, std::string* error)>;

    ActionDispatcher(const Desktop& desktop, const DesktopOutputs& outputs, Handler handler);

    ActionDispatcher(const ActionDispatcher&) = delete;
    ActionDispatcher& operator=(const ActionDispatcher&) = delete;

    // Returns whether the action was consumed. A failure to report goes to `error`, when given.
    bool run(const Keybind& bind, std::string* error = nullptr);

  private:
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();

    Desktop m_desktop;
    const DesktopOutputs& m_outputs;
    Handler m_handler;
  };

} // namespace umbriel
