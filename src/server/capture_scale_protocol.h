#pragma once

struct wl_global;

namespace umbriel {
  class Server;

  class CaptureScaleProtocol {
  public:
    explicit CaptureScaleProtocol(Server& server);
    ~CaptureScaleProtocol();

    CaptureScaleProtocol(const CaptureScaleProtocol&) = delete;
    CaptureScaleProtocol& operator=(const CaptureScaleProtocol&) = delete;

  private:
    wl_global* m_global = nullptr;
  };
} // namespace umbriel
