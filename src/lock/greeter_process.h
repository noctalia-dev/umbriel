#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <wayland-server-core.h>

namespace umbriel {

  // A reservation survives the private client during recovery (protocol/session_lock_crash).
  class GreeterProcess {
  public:
    enum class Mode : uint8_t { Lock, OneShotLogin, ManagedLogin };

    GreeterProcess() = default;
    ~GreeterProcess();
    GreeterProcess(const GreeterProcess&) = delete;
    GreeterProcess& operator=(const GreeterProcess&) = delete;

    [[nodiscard]] bool start(wl_display* display, std::string executable, Mode mode, std::function<void()> ended);
    void stop();
    bool active() const { return m_timer != nullptr; }
    bool login() const { return active() && m_mode != Mode::Lock; }
    bool accept(wl_client* client);
    void activated();
    void lockDestroyed();

  private:
    static void onDestroy(wl_listener* listener, void* data);
    static int onTimer(void* data);
    bool launch();
    void detach();
    bool retryUntilUnlock() const { return m_mode == Mode::ManagedLogin || (m_mode == Mode::Lock && m_activated); }
    void scheduleRecovery();
    void handleTimer();

    wl_display* m_display = nullptr;
    wl_client* m_client = nullptr;
    wl_listener m_destroy{};
    wl_event_source* m_timer = nullptr;
    std::string m_executable;
    std::function<void()> m_ended;
    Mode m_mode = Mode::Lock;
    bool m_bound = false;
    bool m_activated = false;
    size_t m_retries = 0;
  };

} // namespace umbriel
