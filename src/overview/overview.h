#pragma once

#include "core/animatable.h"
#include "core/session_context.h"
#include "focus/desktop.h"
#include "overview/app_icons.h"
#include "overview/card_drag.h"
#include "overview/filmstrip_navigation.h"
#include "overview/filmstrip_pointer.h"
#include "overview/hidden_desktop.h"
#include "overview/hooks.h"
#include "overview/landing.h"
#include "overview/preview_context.h"
#include "overview/search.h"
#include "overview/stage.h"
#include "overview/switcher.h"
#include "overview/zoom.h"

#include <cstdint>

struct wlr_pointer;

namespace umbriel {

  class DesktopOutput;
  class FocusManager;
  class View;
  class Workspace;
  class WorkspaceGroup;

  // Zoomed-out view of every workspace on every output, arranged as one vertical filmstrip per output, or as the window
  // spread. Clients are never reconfigured: the real window trees are hidden and re-rendered as cards sharing the
  // client textures. The overview is also an editor (click to focus, middle-click to close, drag to relocate), so it
  // owns pointer and keyboard input while open, as it does for the window switcher.
  class Overview : public Animatable {
  public:
    Overview(
        const SessionContext& session, const SceneContext& scene, const Desktop& desktop, FocusManager& focus,
        const SurfaceTraits& surfaces, OverviewHooks hooks
    );
    ~Overview() override;
    // Closes at once and stops animating. Views report to the overview until they are gone, so it outlives them.
    void shutdown();

    Overview(const Overview&) = delete;
    Overview& operator=(const Overview&) = delete;

    // Open, opening, or zooming back in, or the switcher is up.
    bool active() const { return m_zoom.active() || switching(); }
    // Open and not already zooming back in: pointer/keyboard edits still apply. The IPC `overview` event reports this
    // as `open`, so clients drop overview-scoped surfaces while the windows are still hidden.
    bool interactive() const { return m_zoom.open() || switching(); }
    bool spread() const { return m_stage.spread() != nullptr; }
    bool switching() const { return m_switcher.isOpen(); }
    // The modal switcher blocks panels even between clicks. Only a pending press blocks a local selector.
    bool hasPointerGrab() const { return switching() || hasPointerPress(); }
    bool hasPointerPress() const;
    // The pointer carries a card or pans.
    bool dragging() const;
    // The cursor image the overview asks for, or null for the default.
    const char* desiredCursor() const;

    WindowSwitcher& switcher() { return m_switcher; }
    CardDrag& cardDrag() { return m_drag; }
    const CardDrag& cardDrag() const { return m_drag; }
    FilmstripNavigation& navigation() { return m_navigation; }

    // Open the workspace overview, or with `spread` the window spread. Opening one mode while the other is up switches
    // to it at once.
    void open(bool spread = false);
    // Close whichever mode is open, otherwise open the requested one. Switching modes is `open`'s job: a toggle never
    // restarts the opening animation of an overview that is already up.
    void toggle(bool spread = false);
    // Zoom back into each output's active workspace, restoring normal focus. The spread activates its highlighted
    // window instead.
    void close() { dismiss(0); }
    // Instant teardown with no animation (session lock, config reload, output loss).
    void forceClose();

    // Touchpad overview swipe. Presenting from closed opens the window spread when `spread`; an open overview keeps its
    // mode. `progress` is rubber-banded by the caller, so it can sit slightly outside [0, 1] at either end.
    // `releaseVelocity` is the speed the fingers were still moving at when they left, in overview progress per second,
    // and is zero for callers that are not a gesture.
    void gestureUpdate(double progress, bool spread);
    void gestureEnd(bool commitOpen, double releaseVelocity = 0);

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    // Advances the zoom and workspace-row animations; returns true while either is still running.
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    // The overview zooms every output at once.
    bool animatesOn(const DesktopOutput* /*output*/) const override { return true; }

    // True while a card mirrors `view`, so its client must keep drawing although its real frame is hidden.
    bool presentsLive(const View* view) const;
    void refreshAppIcons(const View* changed = nullptr);
    void onViewMapped(View* view);
    void onViewUnmapped(View* view, bool animateClose = true);
    void onViewPinnedChanged(View* view);
    void onViewFloatingChanged(View* view);
    void onViewWorkspaceChanged(View* view);
    // A dialog attached to or left `parent`: its card mirrors the dialogs over the window.
    void onViewAttachmentsChanged(View* parent);
    void onWorkspaceActivated(WorkspaceGroup* group);
    void onWorkspaceArranged(Workspace* workspace);
    void onWorkspaceInventoryChanged(WorkspaceGroup* group);
    void onFocusChanged();
    // Rebind cached selections after renderer replacement without advancing policy.
    void refreshEffectBindings();
    // Coalesce card geometry refreshes from view resize animation ticks. Views advance before overlays, so the overview
    // consumes the latest presented size once per frame regardless of how many views resized together.
    void onViewPresentationChanged(View* view);
    void onOutputRemoved(DesktopOutput* output);
    // A background- or bottom-layer surface on `output` mapped, unmapped, or changed layer: the mirrored stack has to
    // catch up while the real bottom layer is hidden.
    void onDesktopLayerChanged(DesktopOutput* output);

    // Input entry points; called while active.
    void handleButton(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec);
    void handleMotion(double lx, double ly, uint32_t timeMsec, bool positionChanged);
    void handleAxisNotch(bool vertical, double direction, double lx, double ly);
    void handleTouchpadAxis(wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly);
    bool handleFallbackKey(uint32_t keysym, uint32_t modifiers);
    // Clear pending badge input for directional focus while interactive. Configured actions retain their regular
    // handlers throughout the closing animation.
    bool handleKeybindAction(KeybindAction action);
    // The workspace row a pointer drag at this point pans. The row extends along its scrolling axis across the whole
    // output, because its cards may overhang the centered workspace preview.
    Workspace* pointerScrollWorkspace(double lx, double ly) const;

  private:
    // Whether a client drag or a hidden session has no claim on the input the overview takes over. A data-device drag
    // owns wlroots' pointer and keyboard grabs until the initiating button is released. Taking input ownership then
    // would hide that release from the drag and leave both grabs active.
    bool inputFree() const;
    bool makeRoomForSwitcher();
    [[nodiscard]] bool beginPresentation(bool spread);
    // Closes as close() does, carrying a released swipe's speed.
    void dismiss(double releaseVelocity);
    // Activates the landing's workspace (no slide, the real trees are hidden) and focuses its window, so its column
    // reveal shares the closing zoom, then closes. Keyboard focus is restored once the zoom lands.
    void land(const OverviewLanding& landing, double releaseVelocity = 0);
    void beginClose(View* focus, double releaseVelocity = 0, bool warpCursor = false);
    // `releaseVelocity` is the speed a gesture left behind, in overview progress per second, and is zero for every
    // other caller.
    void startZoom(double target, bool closing, double releaseVelocity = 0);
    void finishZoom();
    void teardown();
    // Hand the seat back after teardown: `focus`, or normal refocus when null or unmapped.
    void restoreFocus(View* focus);
    // The overview holds the keyboard, but the live target keeps its focus chrome and active state.
    void activateLiveTarget();
    void focusSurvivor(Workspace& workspace, View& closing);
    bool finishKey(const OverviewKeyResult& result);
    bool handleModeKey(uint32_t keysym);
    bool handleArrow(int sign, bool horizontal, KeybindAction action);

    SessionContext m_session;
    Desktop m_desktop;
    FocusManager& m_focus;
    OverviewHooks m_hooks;
    OverviewSearch m_search;
    AppIcons m_icons;
    PreviewContext m_context;
    HiddenDesktop m_hidden;
    OverviewZoom m_zoom;
    OverviewStage m_stage;
    CardDrag m_drag;
    FilmstripNavigation m_navigation;
    FilmstripPointer m_pointer;
    WindowSwitcher m_switcher;

    // The window the running close hands focus to, and whether the pointer goes along.
    View* m_pendingFocus = nullptr;
    bool m_pendingCursorWarp = false;
    bool m_presentationDirty = false;
    bool m_gestureOpenedHere = false;
    // Output under the pointer, which is the output the live target resolves against.
    DesktopOutput* m_pointerOutput = nullptr;
  };

} // namespace umbriel
