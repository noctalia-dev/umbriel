#pragma once

#include <cstdint>
#include <functional>
#include <utility>

namespace umbriel {

  // Inspectable state that changed. The IPC server turns each into a snapshot for its subscribers.
  enum class StateEvent : uint8_t {
    Overview,
    SessionLock,
    KeyboardLayout,
    Submap,
    ScreenCast,
    Windows,
    Workspaces,
    Layers,
    Outputs,
    // A window committed, which a pending `settle` waits for.
    WindowCommitted,
  };

  // Where owners report changes to state that is inspected from outside. Quiet while nobody listens.
  class StateEvents {
  public:
    StateEvents() = default;
    StateEvents(const StateEvents&) = delete;
    StateEvents& operator=(const StateEvents&) = delete;

    void changed(StateEvent what) const {
      if (m_listener) {
        m_listener(what);
      }
    }
    void setListener(std::function<void(StateEvent)> listener) { m_listener = std::move(listener); }

  private:
    std::function<void(StateEvent)> m_listener;
  };

} // namespace umbriel
