#pragma once

#include <functional>
#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_ext_image_capture_source_v1;
struct wlr_ext_image_copy_capture_session_v1;
struct wlr_output;
struct wlr_allocator;
struct wlr_renderer;

namespace umbriel {

  class ClientFrames;
  class SeatFocus;
  class View;
  class ViewRegistry;

  // The ext-image-copy-capture sessions reading outputs and windows, and the window sources they start from.
  class CaptureSessions {
  public:
    struct Hooks {
      // The output a region source copies from, or null for any other source.
      std::function<wlr_output*(wlr_ext_image_capture_source_v1*)> regionOutput;
      // A session began or stopped reading an output.
      std::function<void(wlr_output*)> outputCaptureChanged;
      std::function<void()> sessionEnded;
      // The current renderer and its allocator, which a lost GPU replaces.
      std::function<wlr_renderer*()> renderer;
      std::function<wlr_allocator*()> allocator;
    };

    // Creates the managers. Throws when one is missing.
    CaptureSessions(
        wl_display* display, const ViewRegistry& views, ClientFrames& frames, const SeatFocus& seat, Hooks hooks
    );

    CaptureSessions(const CaptureSessions&) = delete;
    CaptureSessions& operator=(const CaptureSessions&) = delete;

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

    const ViewRegistry& m_views;
    ClientFrames& m_frames;
    const SeatFocus& m_seat;
    Hooks m_hooks;
    wl_event_loop* m_loop;
    std::vector<std::unique_ptr<Watch>> m_sessions;
    wl_listener m_newSession{};
    wl_listener m_toplevelRequest{};
  };

} // namespace umbriel
