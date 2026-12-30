#pragma once

#include "overview/landing.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class CardDrag;
  class DesktopOutput;
  class FilmstripNavigation;
  class OutputPresentation;
  class OverviewStage;
  class View;
  class Workspace;
  struct OverviewHooks;

  // Buttons on the filmstrip: a click enters a window or workspace, the close buttons and the middle button close, a
  // left drag lifts a card, and a middle or right drag pans the strip or steps rows. Presses consumed here never reach
  // the seat.
  class FilmstripPointer {
  public:
    FilmstripPointer(OverviewStage& stage, CardDrag& drag, FilmstripNavigation& navigation, const OverviewHooks& hooks);
    FilmstripPointer(const FilmstripPointer&) = delete;
    FilmstripPointer& operator=(const FilmstripPointer&) = delete;

    [[nodiscard]] std::optional<OverviewLanding>
    button(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec);
    void motion(double lx, double ly, uint32_t timeMsec);

    // The left button is held on something, below the drag threshold.
    bool pressed() const { return m_press.card != nullptr || m_press.workspace != nullptr || m_press.tab != nullptr; }
    // The panning button is held. It owns motion ahead of a card drag and suspends that card's edge scrolling.
    bool panning() const { return m_pan.button != 0; }
    // The panning button moved far enough to pan.
    bool panned() const { return m_pan.moving; }

    void reset();
    // The window closed.
    void forget(const View* view);
    // The window lost its card, or got another one: a press on the old card must not act on the new one.
    void cardGone(const View* view);
    // The window left the overview: a pan that began on its card goes on, but its release no longer closes the window.
    void forgetPanned(const View* view);
    // Ends a pan that began on the window's card.
    void endPanOn(const View* view);
    void leave(const OutputPresentation& output);

  private:
    struct Press {
      // The window whose card was pressed, or the workspace and tab that were when no card was hit.
      View* card = nullptr;
      // Compared by identity until it proves to be a row still.
      Workspace* workspace = nullptr;
      View* tab = nullptr;
      double x = 0;
      double y = 0;
    };
    struct Pan {
      uint32_t button = 0;
      View* card = nullptr;
      DesktopOutput* output = nullptr;
      double x = 0;
      double y = 0;
      // Travel along the output's workspace axis since the last step.
      double travel = 0;
      bool moving = false;
      // Locked across the workspace axis, whether or not a strip was there to pan.
      bool acrossRows = false;
      bool scrolling = false;
    };

    void beginPan(uint32_t button, double lx, double ly);
    void movePan(double lx, double ly, uint32_t timeMsec);
    void endPan();
    std::optional<OverviewLanding> releaseLeft(double lx, double ly);

    OverviewStage& m_stage;
    CardDrag& m_drag;
    FilmstripNavigation& m_navigation;
    const OverviewHooks& m_hooks;
    Press m_press;
    Pan m_pan;
  };

} // namespace umbriel
