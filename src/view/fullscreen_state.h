#pragma once

#include "view/deferred_unfullscreen.h"

#include <cstdint>
#include <utility>

struct wlr_box;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class FocusManager;
  class Overview;
  class View;
  class WorkspaceInventory;
  struct ViewHoverHooks;

  // Whether leaving fullscreen lays the window out again, or leaves that to a caller that goes on to change it.
  enum class FullscreenExitLayout : std::uint8_t {
    Immediate,
    DeferToCaller,
  };

  // Fullscreen as the compositor grants it: toggles, client requests and what a window goes back to afterwards.
  class FullscreenState {
  public:
    FullscreenState(
        View& view, const DesktopOutputs& outputs, WorkspaceInventory& workspaces, Overview& overview,
        FocusManager& focus, const ViewHoverHooks& hover
    );

    FullscreenState(const FullscreenState&) = delete;
    FullscreenState& operator=(const FullscreenState&) = delete;

    // Takes over what the client asks for by itself, where the window's placement allows it.
    void handleRequest();
    // The state alone, for a window whose size the caller configures.
    void setState(bool fullscreen);
    // Size/position to the full output and drop tile clips (exclusive zones do not apply).
    void applyLayout(bool animate = false);
    // Compositor-driven fullscreen toggle (keybind); client requests use handleRequest.
    void toggle();
    // Tell the client it is fullscreen while the window keeps its layout slot, so a video can fill a tile. The
    // compositor treats the window as windowed throughout; a client unfullscreen request leaves this state.
    void toggleWindowed();
    // Focus arrived: leave fullscreen when the client asked for it while it was inactive.
    void applyDeferredExit();
    void set(bool fullscreen, FullscreenExitLayout exitLayout = FullscreenExitLayout::Immediate, bool reveal = true);
    // The output the client asked to be fullscreen on, if it is still laid out.
    DesktopOutput* requestedOutput() const;
    // The output box a fullscreen view rests in, carrying the scrolling column offset its workspace applies.
    wlr_box layoutBox() const;
    // The output box a fullscreen window covers: its workspace's output, else the one under it.
    wlr_box area() const;
    void setWindowed(bool windowed);
    bool committed() const { return m_committed; }
    void noteCommitted(bool fullscreen) { m_committed = fullscreen; }
    // A float toggle dropped fullscreen: tiling the window again restores it.
    void restoreOnTile() { m_refullscreenOnTile = true; }
    bool takeTileRestore() { return std::exchange(m_refullscreenOnTile, false); }
    void forgetPinned() { m_restorePinnedAfterFullscreen = false; }
    void windowUnmapped();

  private:
    View& m_view;
    const DesktopOutputs& m_outputs;
    WorkspaceInventory& m_workspaces;
    Overview& m_overview;
    FocusManager& m_focus;
    const ViewHoverHooks& m_hover;

    bool m_restorePinnedAfterFullscreen = false;
    // The toplevel's fullscreen state as of its last commit, so the commit that leaves fullscreen can be detected.
    bool m_committed = false;
    // Set when a float toggle drops fullscreen: re-tiling restores fullscreen before the layout attach, so the client
    // never sees a transient column-sized configure. Cleared when fullscreen is left by any other path.
    bool m_refullscreenOnTile = false;
    // Inactive client unfullscreen requests wait briefly for xdg or foreign activation. Any later client request or
    // compositor-driven fullscreen change clears the parked request.
    DeferredUnfullscreen m_deferredExit;
    // An X11 window entered through the compositor toggle stays fullscreen until another compositor action releases
    // it. This prevents Wine from immediately undoing the explicit user action with a contradictory EWMH request.
    bool m_compositorOwned = false;
  };

} // namespace umbriel
