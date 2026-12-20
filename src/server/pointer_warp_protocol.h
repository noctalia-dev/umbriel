#pragma once

struct wl_global;

namespace umbriel {
  class Server;

  class PointerWarpProtocol {
  public:
    explicit PointerWarpProtocol(Server& server);
    ~PointerWarpProtocol();

    PointerWarpProtocol(const PointerWarpProtocol&) = delete;
    PointerWarpProtocol& operator=(const PointerWarpProtocol&) = delete;

  private:
    wl_global* m_global = nullptr;
  };
} // namespace umbriel
