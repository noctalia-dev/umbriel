#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  struct SdBus;
  struct sd_bus;
  struct sd_bus_error;
  struct sd_bus_message;

  // The hint belongs to the login session and survives replacement of the lock client.
  class LockedHint {
  public:
    explicit LockedHint(wl_event_loop* loop);
    ~LockedHint();
    LockedHint(const LockedHint&) = delete;
    LockedHint& operator=(const LockedHint&) = delete;

    bool active() const { return m_timer != nullptr; }
    void setLocked(bool locked);

  private:
    static int onReady(int fd, uint32_t mask, void* data);
    static int onTimer(void* data);
    static int onSession(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onUpdated(sd_bus_message* message, void* data, sd_bus_error* error);
    void start();
    void dispatch();
    void finish(bool success);
    void disconnect();

    wl_event_loop* m_loop;
    const SdBus* m_api;
    std::string m_sessionId;
    sd_bus* m_bus = nullptr;
    wl_event_source* m_source = nullptr;
    wl_event_source* m_timer = nullptr;
    std::size_t m_retries = 0;
    std::optional<bool> m_reported;
    bool m_requested = false;
    bool m_sending = false;
    std::optional<bool> m_result;
  };

} // namespace umbriel
