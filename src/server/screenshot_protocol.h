#pragma once

#include <cstdint>

struct wl_resource;
struct wl_client;
struct wlr_box;
namespace umbriel {
  class Screenshots;
  class Server;
  enum class KeybindAction;

  class ScreenshotProtocol {
  public:
    struct Request {
      bool confirm;
      bool freeze;
      int32_t x, y, width, height;
    };

    struct Pointer {
      int fd = -1;
      int x = 0, y = 0, width = 0, height = 0;
    };

    void initialize(Server& server, Screenshots& owner);
    static bool visible(Server& server, const wl_client* client);
    void region(const wlr_box& box) const;
    void image(KeybindAction action, int fd, int width, int height, const Pointer& cursor);
    void cancelled();
    void failed();

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void request(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output, uint32_t confirm,
        uint32_t freeze, int32_t x, int32_t y, int32_t width, int32_t height
    );
    static void disconnect(wl_resource* resource);
    Screenshots* m_owner = nullptr;
    Server* m_server = nullptr;
    wl_resource* m_requester = nullptr;
    uint32_t m_serial = 0;
  };
} // namespace umbriel
