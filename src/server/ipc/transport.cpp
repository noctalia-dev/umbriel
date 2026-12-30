#include "server/ipc/transport.h"

#include "core/log.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("ipc");

    // Binds a listening socket at `path`, replacing what is there, or returns -1.
    int listenAt(const std::string& path) {
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      if (path.size() >= sizeof(addr.sun_path)) {
        kLog.error("IPC socket path too long");
        return -1;
      }
      path.copy(addr.sun_path, path.size());

      const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
      if (fd < 0) {
        kLog.error("failed to create IPC socket: {}", strerror(errno));
        return -1;
      }
      unlink(path.c_str());
      if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        kLog.error("failed to bind IPC socket: {}", strerror(errno));
        ::close(fd);
        return -1;
      }
      if (listen(fd, 4) < 0) {
        kLog.error("failed to listen on IPC socket: {}", strerror(errno));
        ::close(fd);
        unlink(path.c_str());
        return -1;
      }
      return fd;
    }
  } // namespace

  IpcTransport::IpcTransport(wl_event_loop* loop, const std::string& waylandSocketName, IpcConnectionHooks hooks)
      : m_loop(loop), m_hooks(std::move(hooks)),
        m_close([this](const IpcConnection& connection) { close(connection); }) {
    const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    if (runtimeDir == nullptr || runtimeDir[0] == '\0') {
      kLog.error("XDG_RUNTIME_DIR not set, IPC socket disabled");
      return;
    }
    m_path = std::string(runtimeDir) + "/umbriel-" + waylandSocketName + ".sock";
    m_fd = listenAt(m_path);
    if (m_fd < 0) {
      return;
    }
    m_source = wl_event_loop_add_fd(loop, m_fd, WL_EVENT_READABLE, onReadable, this);
    if (m_source == nullptr) {
      kLog.error("failed to register IPC event source");
      ::close(m_fd);
      m_fd = -1;
      unlink(m_path.c_str());
      return;
    }
    kLog.info("IPC listening on {}", m_path);
  }

  IpcTransport::~IpcTransport() {
    if (m_source != nullptr) {
      wl_event_source_remove(m_source);
    }
    if (m_fd >= 0) {
      ::close(m_fd);
      unlink(m_path.c_str());
    }
  }

  int IpcTransport::onReadable(int /*fd*/, uint32_t /*mask*/, void* data) {
    static_cast<IpcTransport*>(data)->accept();
    return 0;
  }

  void IpcTransport::accept() {
    while (true) {
      const int fd = accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (fd >= 0) {
        add(fd);
        continue;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        kLog.warn("failed to accept IPC connection: {}", strerror(errno));
      }
      return;
    }
  }

  void IpcTransport::add(int fd) {
    auto connection = std::make_unique<IpcConnection>(fd, m_hooks, m_close);
    if (!connection->listen(m_loop)) {
      kLog.warn("failed to register IPC connection");
      return;
    }
    m_connections.push_back(std::move(connection));
  }

  void IpcTransport::close(const IpcConnection& connection) {
    const auto entry = std::ranges::find(m_connections, &connection, &std::unique_ptr<IpcConnection>::get);
    if (entry == m_connections.end()) {
      return;
    }
    // Off the list first: what the owner does next can close other connections.
    const std::unique_ptr<IpcConnection> closing = std::move(*entry);
    m_connections.erase(entry);
    m_hooks.closed(*closing);
  }

} // namespace umbriel
