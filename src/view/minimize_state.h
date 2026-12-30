#pragma once

#include <cstdint>

namespace umbriel {

  class FocusManager;
  class Overview;
  class PointerHold;
  class SessionState;
  class StateEvents;
  class View;
  struct SessionContext;
  struct ViewHoverHooks;

  // Minimized windows: hidden, but keeping everything else they have.
  class MinimizeState {
  public:
    MinimizeState(
        View& view, const SessionContext& session, Overview& overview, FocusManager& focus, const PointerHold& hold,
        const ViewHoverHooks& hover
    );

    MinimizeState(const MinimizeState&) = delete;
    MinimizeState& operator=(const MinimizeState&) = delete;

    // Minimized: hidden, but keeping its workspace, floating box, stacking slot, and foreign-toplevel handles. Focusing
    // the window shows it again.
    bool minimized() const { return m_minimized; }
    // Only a mapped, unattached floating window on a workspace can be minimized; tiled, pinned, and scratchpad
    // windows cannot.
    bool eligible() const;
    // Hide or show without checking eligibility. Hiding the focused window hands focus to a replacement.
    void set(bool minimized);
    // Minimize when eligible and not fullscreen or grabbed. True when the window is minimized afterwards.
    bool request();
    void handleRequest(bool minimize);
    void windowUnmapped();
    // Orders minimized windows by when they were hidden; larger is more recent.
    uint64_t serial() const { return m_serial; }
    // Drop the minimized state of a window that can no longer be minimized, and offer the client and the title bar
    // minimize only while it can be.
    void syncEligibility();

  private:
    View& m_view;
    const SessionState& m_session;
    StateEvents& m_events;
    Overview& m_overview;
    FocusManager& m_focus;
    const PointerHold& m_hold;
    const ViewHoverHooks& m_hover;

    bool m_minimized = false;
    uint64_t m_serial = 0;
  };

} // namespace umbriel
