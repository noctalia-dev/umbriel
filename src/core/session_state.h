#pragma once

namespace umbriel {

  // The session facts every part of the compositor honours. The lock controller hides and reveals the session, and the
  // server marks its end.
  class SessionState {
  public:
    // The session is hidden and its windows get no input: a lock is taking or holding the screen, or the display is
    // being handed over at exit. Starts before every output has shown the lock.
    bool hidden() const { return m_hidden; }
    bool stopping() const { return m_stopping; }
    // This compositor runs the login greeter and has no session of its own.
    bool login() const { return m_login; }

    void hide() { m_hidden = true; }
    void reveal() { m_hidden = false; }
    void stop() { m_stopping = true; }
    void setLogin() { m_login = true; }

  private:
    bool m_hidden = false;
    bool m_stopping = false;
    bool m_login = false;
  };

} // namespace umbriel
