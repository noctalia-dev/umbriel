#pragma once

#include <cstdint>

struct wl_resource;
struct wl_client;
namespace umbriel {
  class Screenshots;
  class Server;
  enum class KeybindAction;

  class ScreenshotProtocol {
  public:
    struct Pointer {
      int fd = -1;
      int x = 0, y = 0, width = 0, height = 0;
    };

    void initialize(Server& server, Screenshots& owner);
    static bool visible(Server& server, const wl_client* client);
    bool available() const;
    bool outstanding() const { return m_outstanding; }
    bool freezeScreen() const { return m_freezeScreen; }
    void image(uint32_t serial, KeybindAction action, int fd, int width, int height, const Pointer& cursor);
    void cancelled(uint32_t serial);
    void failed(uint32_t serial);

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void request(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output, uint32_t confirm,
        uint32_t freeze
    );
    static void disconnect(wl_resource* resource);
    Screenshots* m_owner = nullptr;
    Server* m_server = nullptr;
    wl_resource* m_receiver = nullptr;
    bool m_outstanding = false;
    bool m_freezeScreen = true;
  };
} // namespace umbriel
