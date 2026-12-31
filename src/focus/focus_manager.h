#pragma once

#include "core/session_context.h"
#include "focus/desktop.h"
#include "focus/hover_raise.h"

#include <cstdint>
#include <functional>

struct wl_event_loop;
struct wlr_scene_node;
struct wlr_surface;

namespace umbriel {

  class LayerSurface;
  class DesktopOutput;
  class DesktopOutputs;
  class View;
  class Workspace;

  // Why focus is moving. The reason decides whether the layout scrolls to reveal the newly focused window, which is not
  // something the focus mechanism can infer: an interactive grab must not scroll (the tile is about to move and a
  // reveal would shift the grab offsets under the pointer), and a hover has a configurable limit on how far it may
  // scroll before it declines to focus at all.
  enum class FocusReason : uint8_t {
    Directional,  // window-focus-* keybinds, focus-adjacent after tiled close
    PointerPress, // plain click-to-focus
    PointerHover, // follows_mouse enter
    PointerScene, // follows_mouse = "always": a scene change left another window under a stationary pointer
    Grab,         // Mod+drag / Mod+resize start
    DragDrop,     // completed window move or accepted data drop
    Gesture,      // touchpad pan finished: the gesture already placed the strip
    Startup,      // map, setFloating
    Refocus,      // workspace/output switch, layer unfocus, floating refocus after closing
    XdgActivation,
    ForeignActivation,
    MinimizeHandoff, // transfer focus while deferring the successor's raise
  };

  // Who holds keyboard focus, and everything that has to change when that moves. Focus is not one piece of state. It is
  // the seat's keyboard focus, the activation flag each client reads, the focus ring, the foreign-toplevel activation
  // other clients see, the workspace's own idea of its focused view, and the registry's recency order: all of which
  // have to agree. Every method here exists to keep them agreeing through one kind of transition. Layer-shell surfaces
  // and the overview can both take the seat away. When they hold it, focus still tracks internally so it can be
  // replayed on release; the difference is whether the keyboard enter is sent now or deferred.
  class FocusManager {
  public:
    // What a focus change asks of the pointer.
    struct PointerHooks {
      std::function<void()> cancelSceneRefocus;
      // The window under a stationary pointer may have changed: the next eligible hover focuses it again.
      std::function<void()> invalidateHover;
      std::function<void(View&)> releaseRuleConfinement;
      std::function<void()> clearFocusOverridingGrab;
      // The window hover-raise would act on now, or null while the pointer is busy or elsewhere.
      std::function<View*()> hoverTarget;
      // The window under the pointer, or null while a press, a grab or a drag holds the pointer.
      std::function<const View*()> restingOn;
    };

    // What decides who takes the focus of a closing window, read while it is still in its layout and on screen.
    struct ClosingFocus {
      DesktopOutput* output = nullptr;
      // The closing window is pinned above a modal scratchpad, which takes the keyboard back.
      bool backToPad = false;
      // The pointer rested on the closing tile and hover chooses focus: the tile it uncovers takes over.
      bool toRevealedTile = false;
      double pointerX = 0.0;
      double pointerY = 0.0;
    };

    FocusManager(
        SessionContext session, const DesktopOutputs& outputs, Desktop desktop, wl_event_loop* loop,
        PointerHooks pointer
    );

    FocusManager(const FocusManager&) = delete;
    FocusManager& operator=(const FocusManager&) = delete;

    void focusView(View* view, FocusReason reason = FocusReason::Startup);
#if UMBRIEL_HAS_XWAYLAND
    void xwaylandHintsChanged(View* view);
#endif
    // A hit test reports continuous hover; a real re-entry can restart a cancelled dwell.
    void notePointerHover(View* view, bool entered = false) { m_hoverRaise.noteHover(view, entered); }
    void cancelHoverRaise() { m_hoverRaise.cancel(); }

    // A data-device drag suppresses seat keyboard enters while its grab is
    // active. Replay the view whose activation chrome already won once that
    // grab ends, without choosing a new focus target.
    void restoreActivatedViewKeyboardFocus();

    // Reconcile focus after infrastructure changes. A still-valid keyboard
    // focus owner stays authoritative; otherwise focus returns to a visible
    // scratchpad that held it last, or the pointer output supplies a
    // workspace fallback.
    void refocus();
    // Reconcile focus on `preferred`, keeping a visible scratchpad focused.
    // Workspace transitions use this overload; otherwise it delegates to
    // refocusExplicit.
    void refocus(DesktopOutput* preferred);
    // Deliberately select a fallback on `preferred`. Explicit focus actions use
    // this overload, including with null when no output is available.
    void refocusExplicit(DesktopOutput* preferred);
    // A layer is taking the keyboard from `from`; refocus() returns it there unless a window is chosen meanwhile.
    void noteSeatHandoffToLayer(View* from);
    [[nodiscard]] ClosingFocus prepareClose(const View& view) const;
    // Hands the focus of a closing window on, while it still has its place in the layout.
    void replaceClosing(View& view, const ClosingFocus& closing);
    // Hands focus to the tile now under the pointer, once the closing window left the layout.
    void focusRevealedTile(Workspace& workspace, const ClosingFocus& closing);
    // `view` is being destroyed; drop any reference kept for a later refocus.
    void forgetView(View* view);

    // Drop activation, focus ring, and foreign-activated on every mapped view
    // except `except`.
    void deactivateViews(View* except = nullptr);
    // deactivateViews plus a keyboard clear: nothing focused, pointer untouched.
    void clearKeyboardFocus();
    // Keyboard *and* pointer clear, for a session lock taking the seat away
    // entirely.
    void clearNormalFocus();

    // Reconcile top-layer ownership after fullscreen coverage changes, preserving the viewport.
    void refreshLayerFocus(DesktopOutput* output);

    // `view` covers its output: takes the keyboard from a layer there that no longer accepts it.
    void claimFromCoveredLayer(View& view);

    // The view holding the seat's keyboard focus, if any.
    View* seatWindow() const;
    // The output holding keyboard focus, or nullptr when focus is not on any
    // output (no surface, or an unmapped workspace).
    DesktopOutput* output() const;
    // Scratchpad focus follows the seat, not the pointer-selected output. A
    // cursor on another monitor must not expose that monitor's remembered
    // workspace focus to window-relative actions.
    View* scratchpadWindow() const;
    // Whether a detached scratchpad owns the seat: its window holds the keyboard,
    // or no window does while a scratchpad is active on the pointer output.
    bool scratchpadHoldsFocus() const;
    // The window window-relative actions act on: the seat's focused view, else
    // none while a scratchpad holds the seat (the pointer output's remembered
    // focus must not leak), else the active workspace's remembered focus. A
    // layer surface or the overview borrowing the keyboard leaves the answer on
    // that remembered focus.
    View* window() const;

  private:
    [[nodiscard]] bool retainCurrentKeyboardFocus();
    void refocusFallback(DesktopOutput* preferred);
    // The window chosen while an exclusive layer held the seat, or null when it can no longer take focus.
    [[nodiscard]] View* takeDeferredView();

    void applyHoverRaise();

    // Nothing chooses focus while the session is hidden, and nothing needs it once the session ends.
    bool frozen() const;

    SessionContext m_session;
    const DesktopOutputs& m_outputs;
    Desktop m_desktop;
    PointerHooks m_pointer;
    HoverRaise m_hoverRaise;
    View* m_deferredView = nullptr;
    FocusReason m_deferredReason = FocusReason::Startup;
    // The last raise decision focusView made. retainCurrentKeyboardFocus replays it, so a focus kept through a
    // popup grab or a seat handoff restacks exactly as the transition that selected the view did.
    bool m_lastRaise = true;
  };

} // namespace umbriel
