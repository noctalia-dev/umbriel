#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_ext_image_capture_source_v1;
struct wlr_ext_image_copy_capture_session_v1;
struct wlr_output;

namespace umbriel {

  class Server;
  class View;

  // The ext-image-copy-capture sessions reading outputs and windows, and the window sources they start from.
  class CaptureSessions {
  public:
    explicit CaptureSessions(Server& server) : m_server(server) {}

    CaptureSessions(const CaptureSessions&) = delete;
    CaptureSessions& operator=(const CaptureSessions&) = delete;

    // Creates the managers. Throws when one is missing.
    void start();
    // Forgets the live sessions, which outlive this during teardown.
    void disconnect();

    // True while a live session reads `output` as a whole.
    bool captures(const wlr_output* output) const;
    // True while a live session reads `view`'s toplevel capture source.
    bool captures(const View& view) const;
    // True while a live cursor session is attached to a capture source of this output.
    bool readsCursor(const wlr_output* output) const;

  private:
    struct Watch {
      CaptureSessions* owner = nullptr;
      // Owned by wlroots; freed at the end of session_destroy, after the destroy
      // signal has been emitted. This listener runs during that emission and erases
      // the watch, so the pointer stays valid for every use below.
      wlr_ext_image_copy_capture_session_v1* session = nullptr;
      // Identity only; never dereferenced, so output teardown order cannot dangle.
      wlr_output* output = nullptr;
      wl_listener destroy{};
    };
    static void onNewSession(wl_listener* listener, void* data);
    static void onSessionDestroy(wl_listener* listener, void* data);
    static void onToplevelRequest(wl_listener* listener, void* data);
    void refreshRules(const wlr_ext_image_capture_source_v1* source);
    void refreshScreenCast(wlr_output* output);

    Server& m_server;
    std::vector<std::unique_ptr<Watch>> m_sessions;
    wl_listener m_newSession{};
    wl_listener m_toplevelRequest{};
  };

} // namespace umbriel
