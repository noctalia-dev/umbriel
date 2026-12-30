#include "server/ipc/subscriptions.h"

#include "server/ipc/connection.h"
#include "server/ipc/reply.h"

#include <algorithm>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <span>
#include <utility>

namespace umbriel {

  namespace {
    // About one 60 Hz frame, so a brief subscriber pause during a drag stays under the connection's outbound limit.
    constexpr int kSnapshotIntervalMs = 16;

    constexpr uint16_t bit(IpcEvent event) { return static_cast<uint16_t>(1U << std::to_underlying(event)); }

    std::string eventLine(IpcEvent event, nlohmann::json data) {
      return nlohmann::json{{"event", kIpcEventNames[std::to_underlying(event)]}, {"data", std::move(data)}}.dump();
    }
  } // namespace

  static_assert(kIpcEventNames.size() <= 16, "a subscriber keeps one bit per event");

  IpcSubscriptions::IpcSubscriptions(wl_event_loop* loop, Hooks hooks)
      : m_hooks(std::move(hooks)),
        m_pacers{pacer(loop, kPacedGroups[0]), pacer(loop, kPacedGroups[1]), pacer(loop, kPacedGroups[2])} {}

  EventPacer IpcSubscriptions::pacer(wl_event_loop* loop, const PacedGroup& group) {
    return {loop, kSnapshotIntervalMs, [this, &group] {
              for (const IpcEvent event : std::span(group.events).first(group.count)) {
                if ((m_pending & bit(event)) != 0) {
                  m_pending &= static_cast<uint16_t>(~bit(event));
                  publish(event);
                }
              }
            }};
  }

  std::string IpcSubscriptions::subscribe(IpcConnection& connection, const nlohmann::json& request) {
    const auto events = request.find("events");
    if (events == request.end() || !events->is_array() || events->empty()) {
      return ipcError("malformed request").dump();
    }
    uint16_t requested = 0;
    for (const auto& entry : *events) {
      if (!entry.is_string()) {
        return ipcError("malformed request").dump();
      }
      const auto& name = entry.get_ref<const std::string&>();
      const auto* known = std::ranges::find(kIpcEventNames, name);
      if (known == kIpcEventNames.end()) {
        return ipcError("unknown subscription event: " + name).dump();
      }
      requested |= static_cast<uint16_t>(1U << (known - kIpcEventNames.begin()));
    }

    std::string reply;
    for (size_t index = 0; index < kIpcEventNames.size(); ++index) {
      const auto event = static_cast<IpcEvent>(index);
      if ((requested & bit(event)) == 0) {
        continue;
      }
      const std::string line = eventLine(event, m_hooks.snapshot(event));
      // A change waiting for its pacing interval makes this state newer than the one the others have. If that change is
      // undone before the interval ends, the event would match the last one sent, so forget it to reach this one.
      if (m_lastSent[index] != line) {
        m_lastSent[index] = followed(event) ? std::string{} : line;
      }
      if (!reply.empty()) {
        reply += '\n';
      }
      reply += line;
    }

    const auto subscriber = std::ranges::find(m_subscribers, &connection, &Subscriber::connection);
    if (subscriber != m_subscribers.end()) {
      subscriber->events |= requested;
    } else {
      m_subscribers.push_back({.connection = &connection, .events = requested});
    }
    connection.keepOpen();
    connection.clearDeadline();
    return reply;
  }

  bool IpcSubscriptions::contains(const IpcConnection& connection) const {
    return std::ranges::contains(m_subscribers, &connection, &Subscriber::connection);
  }

  void IpcSubscriptions::forget(const IpcConnection& connection) {
    std::erase_if(m_subscribers, [&](const Subscriber& subscriber) { return subscriber.connection == &connection; });
  }

  bool IpcSubscriptions::followed(IpcEvent event) const {
    return std::ranges::any_of(m_subscribers, [event](const Subscriber& subscriber) {
      return (subscriber.events & bit(event)) != 0;
    });
  }

  void IpcSubscriptions::changed(IpcEvent event) {
    for (size_t index = 0; index < kPacedGroups.size(); ++index) {
      const PacedGroup& group = kPacedGroups[index];
      if (std::ranges::contains(std::span(group.events).first(group.count), event)) {
        m_pending |= bit(event);
        m_pacers[index].schedule();
        return;
      }
    }
    publish(event);
  }

  void IpcSubscriptions::publish(IpcEvent event) {
    // A later subscriber still gets a fresh snapshot.
    if (!followed(event)) {
      return;
    }
    std::string line = eventLine(event, m_hooks.snapshot(event));
    // Pacing bounds how often a family is rebuilt; this bounds what leaves the compositor. An arrange that ends where
    // it started, or a window field the event does not carry, wakes no subscriber's JSON parser.
    std::string& last = m_lastSent[std::to_underlying(event)];
    if (last == line) {
      return;
    }
    last = std::move(line);
    std::vector<const IpcConnection*> behind;
    for (const Subscriber& subscriber : m_subscribers) {
      if ((subscriber.events & bit(event)) != 0 && !subscriber.connection->pushEvent(last)) {
        behind.push_back(subscriber.connection);
      }
    }
    for (const IpcConnection* connection : behind) {
      m_hooks.evict(*connection);
    }
  }

#ifdef UMBRIEL_HARNESS
  void IpcSubscriptions::setPacingHeld(bool held) {
    for (EventPacer& pacer : m_pacers) {
      pacer.setIntervalHeld(held);
    }
  }
#endif

} // namespace umbriel
