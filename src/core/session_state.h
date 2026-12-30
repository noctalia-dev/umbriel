#pragma once

#include <chrono>
#include <cstdint>

namespace umbriel {

  // The session facts every part of the compositor honours.
  class SessionState {
  public:
    // The session is hidden and its windows get no input: a lock is taking or holding the screen, or the display is
    // being handed over at exit. Starts before every output has shown the lock.
    bool hidden() const { return m_hidden; }
    // A lock client has the session, from its request until it goes away. Starts before hidden() and can outlast it.
    bool locking() const { return m_locking; }
    // The session's virtual terminal is on screen.
    bool active() const { return m_active; }
    bool stopping() const { return m_stopping; }
    // The compositor is being taken apart: the overview is gone, the windows and workspaces that outlive it are next.
    bool dismantling() const { return m_dismantling; }
    // This compositor runs the login greeter and has no session of its own.
    bool login() const { return m_login; }
    // The user works on the desktop, and nothing is about to take it away.
    bool interactive() const { return m_active && !m_locking && !m_hidden && !m_stopping; }
    // Time since startup finished, which rules for windows opened at startup compare against. Very long before that.
    uint64_t uptimeMs() const {
      return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_started)
          .count();
    }

    void hide() { m_hidden = true; }
    void reveal() { m_hidden = false; }
    void setLocking(bool locking) { m_locking = locking; }
    void setActive(bool active) { m_active = active; }
    void started() { m_started = std::chrono::steady_clock::now(); }
    void stop() { m_stopping = true; }
    void dismantle() { m_dismantling = true; }
    void setLogin() { m_login = true; }

  private:
    std::chrono::steady_clock::time_point m_started;
    bool m_hidden = false;
    bool m_locking = false;
    bool m_active = true;
    bool m_stopping = false;
    bool m_dismantling = false;
    bool m_login = false;
  };

} // namespace umbriel
