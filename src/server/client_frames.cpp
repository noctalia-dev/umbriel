#include "server/client_frames.h"

#include "core/log.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "server/capture_sessions.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <initializer_list>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
    // Slow tick that ferries wl_surface.frame callbacks to mapped toplevels that are off the rendered scene but could
    // not be told they are suspended (X11 windows and xdg clients older than version 6). wlroots' scene helper only
    // walks enabled scene nodes, so such a view otherwise never receives another frame_done and a client that gates its
    // game/network loop on the frame callback stalls. A suspended view gets none: clients such as Firefox detect
    // occlusion only from a long callback gap, and a slow tick reads as a slow display that drops video frames.
    constexpr int kHiddenIntervalMs = 100;
  } // namespace

  void ClientFrames::start() {
    wl_event_loop* loop = wl_display_get_event_loop(m_server.display());
    m_hiddenTimer = wl_event_loop_add_timer(loop, onHiddenTimer, this);
    m_undrawnTimer = wl_event_loop_add_timer(loop, onUndrawnTimer, this);
  }

  void ClientFrames::stop() {
    for (wl_event_source** source : {&m_suspensionIdle, &m_hiddenTimer, &m_undrawnTimer}) {
      if (*source != nullptr) {
        wl_event_source_remove(*source);
        *source = nullptr;
      }
    }
  }

  namespace {
    // wlroots sends no frame callbacks to a surface no output draws, such as one in a column scrolled off every output.
    bool hasUndrawnSurface(const View& view) {
      bool undrawn = false;
      wlr_scene_node_for_each_buffer(
          &view.sceneTree()->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* userData) {
            if (buffer->primary_output == nullptr && wlr_scene_surface_try_from_buffer(buffer) != nullptr) {
              *static_cast<bool*>(userData) = true;
            }
          },
          &undrawn
      );
      return undrawn;
    }

    // Behind a session lock or on a powered-off output, every presented window is undrawn. Nobody can see it or
    // anything that waits on it, so it goes without callbacks instead of drawing through the night.
    bool pacesUndrawn(const Server& server, const View& view) {
      const DesktopOutput* output = view.currentOutput();
      return !server.sessionState().hidden() && output != nullptr && output->wlr()->enabled && hasUndrawnSurface(view);
    }

    bool needsBackgroundRender(const Server& server, const View& view) {
      return view.mapped() && view.backgroundRender() && (!view.presented() || pacesUndrawn(server, view));
    }

    void sendUndrawnFrameDone(const View& view, timespec& now) {
      wlr_scene_node_for_each_buffer(
          &view.sceneTree()->node,
          [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* userData) {
            wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
            if (sceneSurface != nullptr && buffer->primary_output == nullptr) {
              wlr_surface_send_frame_done(sceneSurface->surface, static_cast<timespec*>(userData));
            }
          },
          &now
      );
    }
  } // namespace

  // Sends frame callbacks to toplevels off the rendered scene that could not be suspended (see
  // kHiddenIntervalMs), and to presented ones no output draws while they owe a configure or are X11.
  int ClientFrames::onHiddenTimer(void* data) {
    auto* self = static_cast<ClientFrames*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);

    bool windowWaiting = false;
    for (const auto& view : self->m_server.registry().all()) {
      // A presented view gets its callbacks from the outputs that draw it, including the outgoing workspace mid-slide,
      // and a background_render view no output draws from its own faster tick. A suspended one gets them only to commit
      // a configure it still owes, such as a resize while hidden.
      if (!view->mapped() || (view->suspended() && !view->configureOutstanding())) {
        continue;
      }
      if (needsBackgroundRender(self->m_server, *view)) {
        continue;
      }
      if (view->presented()) {
        // No output draws a surface clipped off every output, so wlroots sends it no callbacks; tick it while it owes a
        // configure, or a client that renders on the callback never commits it. Tick an X11 window regardless: it
        // cannot be suspended, and without callbacks Xwayland completes each synchronous Present only on its one-second
        // fallback, stalling clients that pace all their drawing on one window.
        if (view->configureOutstanding() || (view->xwayland() && pacesUndrawn(self->m_server, *view))) {
          windowWaiting = true;
          sendUndrawnFrameDone(*view, now);
        }
        continue;
      }
      windowWaiting = true;
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }

    self->m_hiddenArmed = false;
    if (windowWaiting) {
      self->arm();
    }
    // Scrolling a column off its output schedules no suspension sync, so the faster tick starts from here.
    self->dispatchBackgroundRender();
    return 0;
  }

  void ClientFrames::arm() {
    // An armed timer keeps its deadline, so a stream of changes cannot postpone the tick.
    if (m_hiddenTimer != nullptr && !m_hiddenArmed) {
      m_hiddenArmed = wl_event_source_timer_update(m_hiddenTimer, kHiddenIntervalMs) == 0;
    }
  }

  namespace {
    // An undrawn background_render window's callback interval: its output's refresh period, or 60 Hz when the output
    // reports none (headless and nested outputs).
    int backgroundRenderIntervalMs(const View& view) {
      const DesktopOutput* output = view.currentOutput();
      const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
      if (refreshMhz <= 0) {
        return 16;
      }
      return std::max(1, (1'000'000 + refreshMhz / 2) / refreshMhz);
    }
  } // namespace

  int ClientFrames::onUndrawnTimer(void* data) {
    static_cast<ClientFrames*>(data)->dispatchBackgroundRender();
    return 0;
  }

  void ClientFrames::dispatchBackgroundRender() {
    if (m_undrawnTimer == nullptr) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t nowMsec = now.tv_sec * 1000 + now.tv_nsec / 1'000'000;
    int delay = 0;
    for (const auto& view : m_server.registry().all()) {
      if (!needsBackgroundRender(m_server, *view)) {
        view->stopBackgroundTick();
        continue;
      }

      // Recompute the deadline at the current output rate without restarting the clock on every suspension sync.
      int remaining = 0;
      if (view->advanceBackgroundTick(nowMsec, backgroundRenderIntervalMs(*view), remaining)) {
        if (view->presented()) {
          sendUndrawnFrameDone(*view, now);
        } else {
          view->forEachSurface(
              [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
                wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
              },
              &now
          );
        }
      }
      delay = delay == 0 ? remaining : std::min(delay, remaining);
    }
    // Zero disarms the timer.
    wl_event_source_timer_update(m_undrawnTimer, delay);
  }

  void ClientFrames::scheduleSuspensionSync() {
    if (m_server.sessionState().stopping() || m_suspensionIdle != nullptr) {
      return;
    }
    m_suspensionIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_server.display()), onSuspensionSyncIdle, this);
    if (m_suspensionIdle == nullptr) {
      kLog.error("failed to register suspension sync idle source");
    }
  }

  void ClientFrames::onSuspensionSyncIdle(void* data) {
    auto* self = static_cast<ClientFrames*>(data);
    self->m_suspensionIdle = nullptr;
    for (const auto& view : self->m_server.registry().all()) {
      view->syncSuspendedState();
    }
    self->dispatchBackgroundRender();
    self->arm();
  }

  bool ClientFrames::rendersOffscreen(const View& view) const {
    if (view.backgroundRender() || (m_server.overview() != nullptr && m_server.overview()->presentsLive(&view))) {
      return true;
    }
    return m_server.captureSessions().captures(view);
  }

} // namespace umbriel
