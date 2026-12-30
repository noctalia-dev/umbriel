#pragma once

#include "focus/desktop.h"

#include <functional>

namespace umbriel {

  class DesktopOutput;
  class SeatFocus;
  class View;
  class WorkspaceGroup;

  // Which windows an output shows, as far as its color, refresh and tearing policies depend on them.
  class OutputContent {
  public:
    OutputContent(const Desktop& desktop, const SeatFocus& seat) : m_desktop(desktop), m_seat(seat) {}

    // Null while the output has no workspaces.
    WorkspaceGroup* workspaces(const DesktopOutput& output) const;
    // The mapped window holding the keyboard, when it is on `output`. Its rules win over the output's own.
    View* focused(const DesktopOutput& output) const;
    // True from the moment any window starts entering fullscreen until its client has committed the exit. Policies such
    // as HDR and adaptive sync must cover both transitions.
    bool holdsFullscreen(const DesktopOutput& output, const View* ignored = nullptr) const;
    // Like holdsFullscreen, but across every workspace of the output, active or not.
    bool holdsFullscreenAnywhere(const DesktopOutput& output) const;
    // Whether `view` is fullscreen on the output's active workspace, or on its way there.
    static bool shownFullscreen(const View& view, const DesktopOutput& output);
    // The first window, most recently focused first, that `accepts` takes, or null.
    View* find(const std::function<bool(const View&)>& accepts) const;
    // The window an output that may tear presents for, or null.
    View* fullscreenPresenter(const DesktopOutput& output) const;
    bool overviewActive() const;
    // Whether a layer surface draws the whole background of the output.
    bool backgroundCovered(const DesktopOutput& output) const;

  private:
    Desktop m_desktop;
    const SeatFocus& m_seat;
  };

} // namespace umbriel
