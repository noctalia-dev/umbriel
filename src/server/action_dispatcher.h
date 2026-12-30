#pragma once

#include <string>

namespace umbriel {

  class Server;
  struct Keybind;

  // The one place an action runs from, whether a bind, an IPC request or the overview asked for it.
  class ActionDispatcher {
  public:
    explicit ActionDispatcher(Server& server) : m_server(server) {}

    ActionDispatcher(const ActionDispatcher&) = delete;
    ActionDispatcher& operator=(const ActionDispatcher&) = delete;

    // Returns whether the action was consumed. A failure to report goes to `error`, when given.
    bool run(const Keybind& bind, std::string* error = nullptr);

  private:
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();

    Server& m_server;
  };

} // namespace umbriel
