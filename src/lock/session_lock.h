#pragma once

#include "core/session_context.h"
#include "scene/node.h"
#include "scene/scene_context.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_output;
struct wlr_scene_tree;
struct wlr_session_lock_surface_v1;
struct wlr_session_lock_v1;
struct wlr_surface;

namespace umbriel {

  class LockedHint;
  class DesktopOutput;
  class DesktopOutputs;
  class SeatFocus;
  class SessionLock;

  class LockSurface : public SceneNode {
  public:
    LockSurface(
        SessionLock& owner, wlr_session_lock_surface_v1* lockSurface, wlr_scene_tree* parent,
        const DesktopOutputs& outputs, SeatFocus& seat
    );
    ~LockSurface();

    LockSurface(const LockSurface&) = delete;
    LockSurface& operator=(const LockSurface&) = delete;

    wlr_session_lock_surface_v1* lockSurface() const { return m_lockSurface; }
    wlr_surface* surface() const;
    wlr_output* output() const;
    bool mapped() const { return m_mapped; }
    void focus();
    // Sizes and places the surface for its output as it is now.
    void configure();

  private:
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onOutputCommit(wl_listener* listener, void* data);

    void handleMap();
    void handleUnmap();
    void handleDestroy();
    void handleOutputCommit();

    SessionLock& m_owner;
    const DesktopOutputs& m_outputs;
    SeatFocus& m_seat;
    wlr_session_lock_surface_v1* m_lockSurface = nullptr;
    wlr_scene_tree* m_sceneTree = nullptr;
    bool m_mapped = false;
    int m_configuredWidth = -1;
    int m_configuredHeight = -1;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_destroy{};
    wl_listener m_outputCommit{};
  };

  // One ext_session_lock_v1 lock: its surfaces, and the wait until every output has presented a frame of the lock.
  class SessionLock {
  public:
    struct Hooks {
      // Every output has its lock surface, or the client took too long. The desktop has to be hidden and covered when
      // this returns: frames committed from then on prove the lock.
      std::function<void()> presenting;
      // Every output presented the lock, which the client has been told.
      std::function<void()> locked;
      std::function<void()> unlocked;
      // The client let go of the lock, after unlocking or by going away. May destroy the lock.
      std::function<void()> destroyed;
      // Which surfaces the user can see changed.
      std::function<void()> visibilityChanged;
    };

    // `hint` is null when nobody has to be told about the lock.
    SessionLock(
        wlr_session_lock_v1* lock, wl_event_loop* loop, LockedHint* hint, SceneContext scene, SessionContext session,
        Hooks hooks
    );
    ~SessionLock();

    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;

    // Waits for the lock surfaces, up to a deadline.
    void start();
    void surfaceMapped(LockSurface& surface);
    void surfaceUnmapped();
    // Deletes the surface.
    void removeSurface(LockSurface& surface);
    // Every output shows the lock.
    bool locked() const;

    void handleOutputCommit(DesktopOutput& output, uint32_t commitSeq);
    void handleOutputPresent(DesktopOutput& output, uint32_t commitSeq, bool presented);
    void handleOutputStateChanged(DesktopOutput& output);
    void outputsChanged();
    void forgetOutput(wlr_output* output);

  private:
    enum class Phase : uint8_t {
      WaitingForSurfaces,
      Presenting,
      Locked,
    };

    struct OutputPresentation {
      wlr_output* output = nullptr;
      uint32_t commitSeq = 0;
      bool hasCommit = false;
      bool presented = false;
    };

    static void onNewSurface(wl_listener* listener, void* data);
    static void onUnlock(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static int onSurfaceDeadline(void* data);

    void handleNewSurface(void* data);
    void handleUnlock();
    void handleDestroy();
    void beginPresenting(bool deadlineExpired);
    void syncOutputPresentations();
    void maybeSendLocked();
    void focusMappedSurface();
    bool outputActive(const DesktopOutput& output) const;
    bool surfacesReady() const;
    OutputPresentation* presentationFor(wlr_output* output);

    SceneContext m_scene;
    SessionContext m_session;
    Hooks m_hooks;
    wl_event_loop* m_loop;
    wlr_session_lock_v1* m_lock = nullptr;
    LockedHint* m_hint = nullptr;
    wlr_scene_tree* m_sceneTree = nullptr;
    wl_event_source* m_surfaceDeadline = nullptr;
    Phase m_phase = Phase::WaitingForSurfaces;
    bool m_unlocked = false;

    wl_listener m_newSurface{};
    wl_listener m_unlock{};
    wl_listener m_destroy{};

    std::vector<std::unique_ptr<LockSurface>> m_surfaces;
    std::vector<OutputPresentation> m_outputPresentations;
  };

} // namespace umbriel
