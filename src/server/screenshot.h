#pragma once

#include "server/screenshot_protocol.h"

#include <memory>
#include <string>
#include <vector>

struct wl_event_source;

namespace umbriel {

  class Server;
  struct Keybind;

  int runScreenshotWorker();

  // One encode and one selection or queued frame keep clipboard delivery ordered and bound GPU memory.
  class Screenshots {
  public:
    Screenshots();
    ~Screenshots();
    void initialize(Server& server);
    // Run a screenshot action. A shell that handles them receives the capture unless the action pipes it.
    bool take(Server& server, const Keybind& bind, std::string* error);
    bool capture(
        Server& server, const Keybind& bind, std::string* error, const ScreenshotProtocol::Request* request = nullptr
    );
    bool selecting() const { return m_selection != nullptr && !m_waitingForRelease; }
    void resumeSelection();
    bool cancelWaitingSelection();
    void cancelSelection();
    void cancelRequest();
    void key(uint32_t key, uint32_t modifiers);
    void spaceReleased();
    void button(uint32_t button, bool pressed);
    void axis(double delta);
    const char* motion();
    void cancel();

  private:
    struct Pending;
    bool start(Server& server);
    bool submit(std::unique_ptr<Pending> pending);
    bool encode(Pending& pending);
    void finishDrag();
    void confirm(ScreenshotProtocol::Action action = ScreenshotProtocol::Action::Default);
    void finish();
    void clearSelection();
    std::unique_ptr<Pending> m_selection;
    bool m_waitingForRelease = false;
    std::unique_ptr<Pending> m_queued;
    ScreenshotProtocol m_protocol;
    bool m_delegated = false;
    bool m_lockScreen = false;
    ScreenshotProtocol::Action m_action = ScreenshotProtocol::Action::Default;
    std::vector<ScreenshotProtocol::Frame> m_frames;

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
