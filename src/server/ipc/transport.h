#pragma once

#include "server/ipc/connection.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <wayland-server-core.h>

namespace umbriel {

  // The listening socket and its connections.
  class IpcTransport {
  public:
    IpcTransport(wl_event_loop* loop, const std::string& waylandSocketName, IpcConnectionHooks hooks);
    ~IpcTransport();

    IpcTransport(const IpcTransport&) = delete;
    IpcTransport& operator=(const IpcTransport&) = delete;

    // Does nothing for a connection that is already gone.
    void close(const IpcConnection& connection);

  private:
    static int onReadable(int fd, uint32_t mask, void* data);

    void accept();
    void add(int fd);

    wl_event_loop* m_loop;
    IpcConnectionHooks m_hooks;
    IpcConnection::CloseFn m_close;
    std::string m_path;
    int m_fd = -1;
    wl_event_source* m_source = nullptr;
    std::vector<std::unique_ptr<IpcConnection>> m_connections;
  };

} // namespace umbriel
