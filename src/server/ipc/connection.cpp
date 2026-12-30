#include "server/ipc/connection.h"

#include "core/log.h"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("ipc");
    constexpr size_t kMaxRequestSize = 65536;
    // A subscriber that stops reading must not grow the compositor's heap without bound.
    constexpr size_t kMaxOutboundBacklog = 256 * 1024;
    constexpr int kRequestTimeoutMs = 1000;
  } // namespace

  IpcConnection::IpcConnection(int fd, const IpcConnectionHooks& hooks, const CloseFn& close)
      : m_hooks(hooks), m_close(close), m_fd(fd) {}

  IpcConnection::~IpcConnection() {
    if (m_source != nullptr) {
      wl_event_source_remove(m_source);
    }
    clearDeadline();
    ::close(m_fd);
  }

  bool IpcConnection::listen(wl_event_loop* loop) {
    m_source = wl_event_loop_add_fd(loop, m_fd, WL_EVENT_READABLE, onEvent, this);
    m_deadline = wl_event_loop_add_timer(loop, onDeadline, this);
    return m_source != nullptr && m_deadline != nullptr && setDeadline(kRequestTimeoutMs);
  }

  std::optional<pid_t> IpcConnection::peerPid() const {
    ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (getsockopt(m_fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0) {
      return std::nullopt;
    }
    return credentials.pid;
  }

  void IpcConnection::closeAfterReply() {
    m_keepOpen = false;
    m_inputLimit.reset();
  }

  bool IpcConnection::setDeadline(int ms) { return wl_event_source_timer_update(m_deadline, ms) >= 0; }

  void IpcConnection::clearDeadline() {
    if (m_deadline != nullptr) {
      wl_event_source_remove(m_deadline);
      m_deadline = nullptr;
    }
  }

  void IpcConnection::hold(int timeoutMs) {
    m_held = true;
    // Nothing more is read from a waiting connection, and a client that half-closes must not end the wait.
    wl_event_source_fd_update(m_source, 0);
    if (m_deadline != nullptr) {
      static_cast<void>(setDeadline(timeoutMs));
    }
  }

  void IpcConnection::release(std::string reply) {
    m_held = false;
    queueReply(std::move(reply));
    // Callers may still hold the connection, so a failed update is left to the deadline to clean up.
    static_cast<void>(wl_event_source_fd_update(m_source, WL_EVENT_WRITABLE));
  }

  bool IpcConnection::pushEvent(std::string_view line) {
    if (!m_keepOpen) {
      return true;
    }
    if (m_writing) {
      // The output keeps everything written so far; only the undrained tail counts against the cap.
      const size_t backlog = m_output.size() - m_written;
      if (backlog + line.size() + 1 > kMaxOutboundBacklog) {
        kLog.warn("subscriber fd {} is not draining ({} bytes queued), disconnecting", m_fd, backlog);
        return false;
      }
    } else {
      m_output.clear();
      m_written = 0;
      m_writing = true;
    }
    m_output += line;
    m_output += '\n';
    wl_event_source_fd_update(m_source, WL_EVENT_READABLE | WL_EVENT_WRITABLE);
    return true;
  }

  int IpcConnection::onEvent(int /*fd*/, uint32_t mask, void* data) {
    auto* self = static_cast<IpcConnection*>(data);
    if (!self->process(mask)) {
      self->m_close(*self);
    }
    return 0;
  }

  int IpcConnection::onDeadline(void* data) {
    auto* self = static_cast<IpcConnection*>(data);
    if (self->m_held) {
      self->m_hooks.holdExpired(*self);
    } else {
      self->m_close(*self);
    }
    return 0;
  }

  bool IpcConnection::process(uint32_t mask) {
    if ((mask & WL_EVENT_ERROR) != 0) {
      return false;
    }
    bool mayRead = (mask & (WL_EVENT_READABLE | WL_EVENT_HANGUP)) != 0;
    while (true) {
      if (!m_writing) {
        if (m_held || (!mayRead && !m_input.contains('\n'))) {
          return true;
        }
        if (!read()) {
          return false;
        }
        mayRead = false;
      }
      if (m_writing && !write()) {
        return false;
      }
      if (m_writing || !m_input.contains('\n')) {
        return true;
      }
    }
  }

  bool IpcConnection::read() {
    char chunk[4096];
    while (true) {
      if (const size_t newline = m_input.find('\n'); newline != std::string::npos) {
        const std::string line = m_input.substr(0, newline);
        m_input.erase(0, newline + 1);
        answer(line);
        return true;
      }
      const ssize_t size = recv(m_fd, chunk, sizeof(chunk), 0);
      if (size > 0) {
        m_input.append(chunk, static_cast<size_t>(size));
        if (m_inputLimit && m_input.size() > *m_inputLimit) {
          return false;
        }
        if (m_input.size() > kMaxRequestSize) {
          // Close after the error even when subscribed, or input would keep growing.
          m_input.clear();
          closeAfterReply();
          queueReply(R"({"err":"request too long"})");
          return true;
        }
        continue;
      }
      if (size == 0) {
        if (m_input.empty()) {
          return false;
        }
        answer(std::exchange(m_input, {}));
        return true;
      }
      if (errno == EINTR) {
        continue;
      }
      return errno == EAGAIN || errno == EWOULDBLOCK;
    }
  }

  void IpcConnection::answer(std::string_view line) {
    if (auto reply = m_hooks.request(*this, line)) {
      queueReply(std::move(*reply));
    }
  }

  void IpcConnection::queueReply(std::string reply) {
    // A command may have pushed an event into the output already; keep it ahead of the reply.
    if (m_writing) {
      m_output += reply;
    } else {
      m_output = std::move(reply);
      m_written = 0;
      m_writing = true;
    }
    m_output += '\n';
    if (m_trackedReplyEnd == kReplyNotQueued) {
      // A subscriber may queue more events behind this reply before it drains.
      m_trackedReplyEnd = m_output.size();
    }
  }

  bool IpcConnection::write() {
    while (m_written < m_output.size()) {
      const ssize_t size = send(m_fd, m_output.data() + m_written, m_output.size() - m_written, MSG_NOSIGNAL);
      if (size > 0) {
        m_written += static_cast<size_t>(size);
        if (m_trackedReplyEnd && m_written >= *m_trackedReplyEnd) {
          m_trackedReplyEnd.reset();
        }
        continue;
      }
      if (size < 0 && errno == EINTR) {
        continue;
      }
      if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return wl_event_source_fd_update(m_source, WL_EVENT_WRITABLE) >= 0;
      }
      return false;
    }
    if (!m_keepOpen) {
      return false;
    }
    m_output.clear();
    m_written = 0;
    m_writing = false;
    return wl_event_source_fd_update(m_source, WL_EVENT_READABLE) >= 0;
  }

} // namespace umbriel
