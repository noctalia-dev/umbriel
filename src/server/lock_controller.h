#pragma once

#include "lock/greeter_process.h"

#include <cstdint>
#include <memory>
#include <string>
#include <wayland-server-core.h>

struct wlr_scene_rect;
struct wlr_session_lock_manager_v1;
struct wlr_session_lock_v1;

namespace umbriel {
  class LockedHint;
  class Server;
  class SessionLock;

  // Decides when the session is locked, hides it while it is, and runs the greeter that unlocks it. SessionLock is the
  // protocol side of one lock.
  class LockController {
  public:
    enum class State : uint8_t { Unlocked, Pending, Locked };

    explicit LockController(Server& server);
    ~LockController();

    LockController(const LockController&) = delete;
    LockController& operator=(const LockController&) = delete;

    void connect(wlr_session_lock_manager_v1* manager);
    void disconnect();
    void createHint(wl_event_loop* loop);
    void clear();

    // Whether the session is hidden and its windows get no input. Isolation starts before every output has shown the
    // lock, which is what State::Locked reports.
    bool active() const { return m_active; }
    State state() const { return m_state; }
    // Counts locks, so a client can tell one from the next.
    uint64_t cycle() const { return m_cycle; }
    // Who tells logind about the lock: "umbriel", "desktop" or "none".
    const char* hintOwner() const;
    // The lock a client holds, from its request until it goes away.
    SessionLock* session() const { return m_session.get(); }
    wlr_scene_rect* blank() const { return m_blank; }

    [[nodiscard]] bool request(std::string* error);
    void activate(SessionLock* lock);
    void confirm() { setState(State::Locked); }
    void unlock();
    void remove(SessionLock* lock);
    // Cuts windows off from input while the display is handed over at exit. Not a lock, and never undone.
    void isolateForExit() { m_active = true; }
    void updateBlank();

    [[nodiscard]] bool startLogin(const char* executable);
    bool login() const { return m_greeter.login(); }
    void stopGreeter() { m_greeter.stop(); }

  private:
    static void onNewLock(wl_listener* listener, void* data);

    void begin(wlr_session_lock_v1* lock);
    void setState(State state);
    void setBlankEnabled(bool enabled);

    Server& m_server;
    GreeterProcess m_greeter;
    std::unique_ptr<LockedHint> m_hint;
    std::unique_ptr<SessionLock> m_session;
    wlr_scene_rect* m_blank = nullptr;
    State m_state = State::Unlocked;
    uint64_t m_cycle = 0;
    bool m_active = false;
    // Name of the output that held keyboard focus when the session locked, so
    // unlocking restores focus there instead of wherever the cursor rests.
    // Empty when no window was focused or that output is gone.
    std::string m_focusOutput;
    wl_listener m_newLock{};
  };

} // namespace umbriel
