#pragma once

#include "server/screenshot_protocol.h"

#include <memory>
#include <string>

struct wl_event_source;

namespace umbriel {

  class Server;
  struct Keybind;

  int runScreenshotWorker();

  // One outstanding encode bounds GPU buffers and keeps clipboard updates in capture order.
  class Screenshots {
  public:
    Screenshots();
    ~Screenshots();
    void initialize(Server& server);
    bool capture(
        Server& server, const Keybind& bind, std::string* error, uint32_t serial = 0, bool requireConfirmation = true,
        bool freeze = true
    );
    bool selecting() const { return m_selection != nullptr; }
    void cancelSelection();
    void receiverDisconnected();
    void key(uint32_t key, uint32_t modifiers);
    void button(uint32_t button, bool pressed);
    const char* motion();
    void cancel();

  private:
    struct Pending;
    bool start(Server& server);
    bool submit(Pending& pending);
    void confirm();
    void finish();
    void clearSelection();
    std::unique_ptr<Pending> m_selection;
    ScreenshotProtocol m_protocol;
    bool m_delegated = false;
    uint32_t m_serial = 0;
    KeybindAction m_action{};
    int m_width = 0;
    int m_height = 0;

    Server* m_server = nullptr;
    wl_event_source* m_ready = nullptr;
    wl_event_source* m_idle = nullptr;
    int m_socket = -1;
    int m_resultFd = -1;
    ScreenshotProtocol::Pointer m_pointer;
    std::string m_command;
    bool m_copy = false;
  };

} // namespace umbriel
