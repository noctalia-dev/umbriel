#include "lock/locked_hint.h"

#include "core/log.h"
#include "core/sd_bus.h"

#include <array>
#include <cstdlib>
#include <poll.h>
#include <utility>
#include <wayland-server-core.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("lock");
    constexpr int kTimeoutMs = 2000;
    constexpr std::array kRetryDelaysMs{250, 1000, 4000};
    constexpr auto kLogin = "org.freedesktop.login1";
  } // namespace

  LockedHint::LockedHint(wl_event_loop* loop) : m_loop(loop), m_api(sdBus()) {
    const char* id = std::getenv("XDG_SESSION_ID");
    if (m_api != nullptr && id != nullptr && *id != '\0') {
      m_sessionId = id;
      m_timer = wl_event_loop_add_timer(m_loop, onTimer, this);
      setLocked(false);
    }
  }

  LockedHint::~LockedHint() {
    disconnect();
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void LockedHint::setLocked(bool locked) {
    m_requested = locked;
    m_retries = 0;
    if (m_timer != nullptr && m_bus == nullptr && m_reported != locked) {
      start();
    }
  }

  void LockedHint::start() {
    m_sending = m_requested;
    m_result.reset();
    if (m_api->openSystem(&m_bus) < 0) {
      finish(false);
      return;
    }
    const int fd = m_api->getFd(m_bus);
    if (fd < 0) {
      finish(false);
      return;
    }
    m_source = wl_event_loop_add_fd(m_loop, fd, WL_EVENT_READABLE | WL_EVENT_WRITABLE, onReady, this);
    if (m_source == nullptr
        || wl_event_source_timer_update(m_timer, kTimeoutMs) < 0
        || m_api->callMethodAsync(
               m_bus, nullptr, kLogin, "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "GetSession",
               onSession, this, "s", m_sessionId.c_str()
           ) < 0) {
      finish(false);
    }
  }

  int LockedHint::onSession(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<LockedHint*>(data);
    const char* path = nullptr;
    if (self.m_api->messageGetError(message) != nullptr || self.m_api->messageRead(message, "o", &path) <= 0) {
      self.m_result = false;
      return 1;
    }
    // The session may have returned to its previous state during GetSession.
    self.m_sending = self.m_requested;
    if (self.m_reported == self.m_sending) {
      self.m_result = true;
      return 1;
    }
    const int result = self.m_api->callMethodAsync(
        self.m_bus, nullptr, kLogin, path, "org.freedesktop.login1.Session", "SetLockedHint", onUpdated, &self, "b",
        static_cast<int>(self.m_sending)
    );
    if (result < 0) {
      self.m_result = false;
    }
    return 1;
  }

  int LockedHint::onUpdated(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<LockedHint*>(data);
    self.m_result = self.m_api->messageGetError(message) == nullptr;
    return 1;
  }

  int LockedHint::onReady(int, uint32_t mask, void* data) {
    auto& self = *static_cast<LockedHint*>(data);
    if ((mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) != 0) {
      self.finish(false);
    } else {
      self.dispatch();
    }
    return 0;
  }

  int LockedHint::onTimer(void* data) {
    auto& self = *static_cast<LockedHint*>(data);
    if (self.m_bus != nullptr) {
      self.finish(false);
    } else {
      self.start();
    }
    return 0;
  }

  void LockedHint::dispatch() {
    int result = 0;
    do {
      result = m_api->process(m_bus, nullptr);
      if (m_result.has_value()) {
        finish(*m_result);
        return;
      }
    } while (result > 0);

    const int events = m_api->getEvents(m_bus);
    uint32_t mask = 0;
    if ((events & POLLIN) != 0) {
      mask |= WL_EVENT_READABLE;
    }
    if ((events & POLLOUT) != 0) {
      mask |= WL_EVENT_WRITABLE;
    }
    if (result < 0 || events < 0 || wl_event_source_fd_update(m_source, mask) < 0) {
      finish(false);
    }
  }

  void LockedHint::finish(bool success) {
    wl_event_source_timer_update(m_timer, 0);
    disconnect();
    if (success) {
      m_reported = m_sending;
    } else {
      m_reported.reset();
      kLog.debug("failed to set logind LockedHint to {}", m_sending);
    }
    // Serialize writes so a slow lock reply cannot overtake the following unlock.
    if (m_requested != m_sending) {
      start();
    } else if (!success && m_retries < kRetryDelaysMs.size()) {
      // The startup clear may be the only update for the lifetime of the session.
      wl_event_source_timer_update(m_timer, kRetryDelaysMs.at(m_retries++));
    }
  }

  void LockedHint::disconnect() {
    if (m_source != nullptr) {
      wl_event_source_remove(std::exchange(m_source, nullptr));
    }
    if (m_bus != nullptr) {
      m_bus = m_api->closeUnref(m_bus);
    }
  }

} // namespace umbriel
