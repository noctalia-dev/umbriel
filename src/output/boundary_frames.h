#pragma once

#include "output/session_handoff.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <wayland-server-core.h>

struct wlr_output_event_present;
struct wlr_output_state;
struct wlr_renderer;
struct wlr_scene_node;
struct wlr_scene_rect;

namespace umbriel {

  class DesktopOutput;
  class SceneRoots;
  class SessionState;

  // What an output shows at the edges of a session: the login manager's picture until the desktop has a background, an
  // opaque mask while a configured frame has no place in the layout yet, and the last frame before another session
  // takes the display.
  class BoundaryFrames {
  public:
    struct MaskDeleter {
      wlr_scene_node* wallpaper = nullptr;
      wlr_scene_node* background = nullptr;
      void operator()(wlr_scene_rect* mask) const;
    };
    // Keep the opaque mask and any public wallpaper above it through the commit.
    using Mask = std::unique_ptr<wlr_scene_rect, MaskDeleter>;

    BoundaryFrames(
        const DesktopOutput& output, const SceneRoots& roots, const SessionState& session, const SessionHandoff& handoff
    );
    ~BoundaryFrames();

    BoundaryFrames(const BoundaryFrames&) = delete;
    BoundaryFrames& operator=(const BoundaryFrames&) = delete;

    // Shows the login manager's picture, if it left one for this output.
    void start();
    bool startupFrameShown() const { return m_startup.node != nullptr; }
    void clearStartupFrame();
    // Fits the picture to the output, or to the geometry `pending` is about to give it.
    void placeStartupFrame(const wlr_output_state* pending = nullptr) const;
    void placeStartupFrame(const wlr_box& box) const { m_startup.place(box); }
    // Moves the picture from the desktop onto the greeter's lock.
    void liftAbove(wlr_scene_rect& lockBlank) const;

    // The first frame of a login waits for the saved layout of all outputs.
    void awaitLayout() { m_awaitingLayout = true; }
    bool awaitingLayout() const { return m_awaitingLayout; }
    void layoutSettled() { m_awaitingLayout = false; }

    // Covers a frame configured by `state`, so that nothing it was not meant to show is exposed. Null on failure.
    Mask mask(const wlr_output_state& state) const;

    // Whether the frame handed to the next session has been presented or has failed.
    bool handoffSettled() const;
    // Whether the handoff frame can be drawn now.
    bool handoffDue() const;
    void drawHandoff(wlr_renderer* renderer, bool hdr);
    // Turns off an output that did not confirm the frame: its old content may still be up.
    void finishHandoff();
    void presented(const wlr_output_event_present& event);

  private:
    static int onStartupTimeout(void* data);

    const DesktopOutput& m_output;
    const SceneRoots& m_roots;
    const SessionState& m_session;
    const SessionHandoff& m_handoff;
    StartupFrame m_startup;
    wl_event_source* m_startupTimer = nullptr;
    bool m_awaitingLayout = false;
    bool m_firstPresented = false;
    std::optional<uint32_t> m_handoffCommit;
    std::optional<bool> m_handoffPresented;
  };

} // namespace umbriel
