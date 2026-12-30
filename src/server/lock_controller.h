#pragma once

#include "core/session_context.h"
#include "lock/greeter_process.h"
#include "scene/scene_context.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <wayland-server-core.h>

struct wlr_scene_rect;
struct wlr_session_lock_v1;

namespace umbriel {
  class LockedHint;
  class Permissions;
  class Screenshots;
  class SessionIsolation;
  class SessionLock;

  // Decides when the session is locked and covers it, and runs the greeter that unlocks it. SessionLock is the protocol
  // side of one lock, SessionIsolation hides the desktop.
  class LockController {
  public:
    // Pending from the request until every output has presented the lock. The desktop is hidden sometime in between.
    enum class State : uint8_t { Unlocked, Pending, Locked };

    struct Hooks {
      // A lock client took the session, or let go of it.
      std::function<void(bool held)> lockHeld;
      // Which surfaces the user can see changed.
      std::function<void()> visibilityChanged;
      // The login succeeded, or its greeter is gone.
      std::function<void()> endCompositor;
    };

    LockController(
        SceneContext scene, SessionContext session, SessionIsolation& isolation, Permissions& permissions,
        Screenshots& screenshots, Hooks hooks
    );
    ~LockController();

    LockController(const LockController&) = delete;
    LockController& operator=(const LockController&) = delete;

    // Serves ext_session_lock_v1. Without it no lock can be taken.
    void connect(wl_display* display);
    void disconnect();
    void createHint(wl_event_loop* loop);
    void clear();

    State state() const { return m_state; }
    // Counts locks, so a client can tell one from the next.
    uint64_t cycle() const { return m_cycle; }
    // Who tells logind about the lock: "umbriel", "desktop" or "none".
    const char* hintOwner() const;
    // The lock a client holds, from its request until it goes away.
    SessionLock* session() const { return m_session.get(); }
    // The opaque cover under the lock surfaces.
    wlr_scene_rect* blank() const { return m_blank; }
    void updateBlank();

    [[nodiscard]] bool request(std::string* error);

    [[nodiscard]] bool startLogin(const char* executable);
    bool login() const { return m_greeter.login(); }
    void stopGreeter() { m_greeter.stop(); }

  private:
    static void onNewLock(wl_listener* listener, void* data);

    void begin(wlr_session_lock_v1* lock);
    // The lock is ready to take the screen.
    void activate();
    void unlock();
    // The client let go of its lock. Unless it unlocked, the session stays hidden behind the cover.
    void release();
    void setState(State state);
    void setBlankEnabled(bool enabled);

    SceneContext m_scene;
    SessionContext m_sessionContext;
    SessionIsolation& m_isolation;
    Permissions& m_permissions;
    Screenshots& m_screenshots;
    Hooks m_hooks;
    wl_display* m_display = nullptr;
    GreeterProcess m_greeter;
    std::unique_ptr<LockedHint> m_hint;
    std::unique_ptr<SessionLock> m_session;
    wlr_scene_rect* m_blank = nullptr;
    State m_state = State::Unlocked;
    uint64_t m_cycle = 0;
    wl_listener m_newLock{};
  };

} // namespace umbriel
