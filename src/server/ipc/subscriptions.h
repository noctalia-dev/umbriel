#pragma once

#include "core/ipc_commands.h"
#include "server/event_pacer.h"

#include <array>
#include <cstdint>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>
#include <wayland-server-core.h>

namespace umbriel {

  class IpcConnection;

  // Which connection follows which events, and when an event goes out. A family that recomputes to what it last sent
  // is dropped rather than woken through to every subscriber.
  class IpcSubscriptions {
  public:
    struct Hooks {
      // A family's current state, the `data` of its event.
      std::function<nlohmann::json(IpcEvent)> snapshot;
      // Closes a subscriber that does not drain its events.
      std::function<void(const IpcConnection&)> evict;
    };

    IpcSubscriptions(wl_event_loop* loop, Hooks hooks);

    // Handles a subscribe request. The reply is the current state of every family it names.
    std::string subscribe(IpcConnection& connection, const nlohmann::json& request);
    bool contains(const IpcConnection& connection) const;
    void forget(const IpcConnection& connection);

    // The family may have changed. Those that can change on every pointer motion or layer commit are paced, because
    // each event is a full snapshot.
    void changed(IpcEvent event);
#ifdef UMBRIEL_HARNESS
    void setPacingHeld(bool held);
#endif

  private:
    // Families that share a pacing interval. Outputs name their active workspace, so a change to both goes out
    // together, outputs first.
    struct PacedGroup {
      std::array<IpcEvent, 2> events;
      size_t count;
    };
    static constexpr std::array kPacedGroups{
        PacedGroup{{IpcEvent::Windows}, 1},
        PacedGroup{{IpcEvent::Layers}, 1},
        PacedGroup{{IpcEvent::Outputs, IpcEvent::Workspaces}, 2},
    };

    struct Subscriber {
      IpcConnection* connection;
      // One bit per IpcEvent.
      uint16_t events;
    };

    EventPacer pacer(wl_event_loop* loop, const PacedGroup& group);
    void publish(IpcEvent event);
    bool followed(IpcEvent event) const;

    Hooks m_hooks;
    std::vector<Subscriber> m_subscribers;
    // The last line each family sent, indexed by IpcEvent. Empty when a subscriber was given a newer state than the
    // others have, so the next event goes out whatever it holds.
    std::array<std::string, kIpcEventNames.size()> m_lastSent;
    // The paced families that changed since they were last published, one bit per IpcEvent.
    uint16_t m_pending = 0;
    std::array<EventPacer, kPacedGroups.size()> m_pacers;
  };

} // namespace umbriel
