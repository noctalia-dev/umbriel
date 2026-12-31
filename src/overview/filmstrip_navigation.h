#pragma once

#include "overview/navigation.h"
#include "workspace/window_focus.h"

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_pointer;

namespace umbriel {

  class CardDrag;
  class DesktopOutput;
  class FilmstripPointer;
  class FocusManager;
  class OverviewStage;
  class View;
  class Workspace;
  enum class WorkspaceAxis;

  // Moves through the filmstrip: across workspace rows, and along the strip of one row. A swipe or finger scroll in
  // flight keeps the output, row and device it began on.
  class FilmstripNavigation {
  public:
    FilmstripNavigation(
        OverviewStage& stage, CardDrag& drag, const FilmstripPointer& pointer, FocusManager& focus,
        const WindowSearch& search
    );
    ~FilmstripNavigation();
    FilmstripNavigation(const FilmstripNavigation&) = delete;
    FilmstripNavigation& operator=(const FilmstripNavigation&) = delete;

    // Swipe and finger-scroll input both arrive as content-direction deltas and share one lifetime; the source only
    // selects the travel distances and decides who may end the gesture.
    void begin(wlr_pointer* pointer, NavigationSource source, double lx, double ly);
    void update(double dx, double dy, uint32_t timeMsec);
    void end(bool cancelled, uint32_t timeMsec, NavigationSource source);
    // Ends whatever is in flight as if the fingers left now.
    void release(uint32_t timeMsec) { end(false, timeMsec, m_source); }
    // Drops an unfinished gesture whatever its source, leaving the filmstrip to settle on the active workspace.
    void cancel() { end(true, 0, m_source); }
    bool on(const DesktopOutput* output) const { return m_output != nullptr && m_output == output; }
    // The output is going away, and may already be tearing down its workspaces.
    void leave(const DesktopOutput* output);

    // Finger-scroll samples, combined at the pointer frame. A zero delta stops the axis.
    void axis(wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly);
    void frame();
    bool scrolling() const { return m_pointer != nullptr && m_source == NavigationSource::Scroll; }

    // One wheel notch at a point: a row along the workspace axis, a column across it.
    void step(bool vertical, int sign, double lx, double ly);
    // The window a step along the strip or across its rows reaches from the focused one of `workspace`, or null.
    View* windowTowards(Workspace& workspace, bool horizontal, int sign) const;
    // Steps the active workspace `delta` rows down the filmstrip on `output` (null: wherever the pointer is).
    void selectRelative(int delta, DesktopOutput* output);

    // A wheel notch took over an axis of a card drag. The device keeps the stream until its stop, but further travel
    // starts from the wheel's destination.
    void yieldToWheel(bool vertical, bool fingerOwned);
    // A held card moved over `output` and the strip of `row`, either of which may be null.
    void followDrag(DesktopOutput* output, Workspace* row);

  private:
    static void onDeviceDestroyed(wl_listener* listener, void* data);
    // The row the gesture began on, or null once it was pruned.
    Workspace* row() const;
    WorkspaceAxis axisOf(const DesktopOutput& output) const;
    bool alongRows() const;
    double position() const { return m_start + m_travel.position() * m_scale; }
    void updateRows();
    void updateStrip(Workspace& workspace);
    void endRows(DesktopOutput& output, bool cancelled);
    void endStrip(Workspace& workspace, bool cancelled);
    void focusTarget(Workspace& workspace, View& target);

    OverviewStage& m_stage;
    CardDrag& m_drag;
    const FilmstripPointer& m_buttons;
    FocusManager& m_focus;
    WindowSearch m_search;

    OverviewNavigation m_travel;
    DesktopOutput* m_output = nullptr;
    // Compared by identity until row() finds it alive.
    Workspace* m_workspace = nullptr;
    wlr_pointer* m_pointer = nullptr;
    wl_listener m_deviceDestroy{};
    NavigationSource m_source = NavigationSource::Scroll;
    bool m_horizontalRows = false;
    // Set once the axis locked, with where the rows or strip were then.
    bool m_started = false;
    double m_start = 0;
    double m_scale = 1;
    bool m_centered = false;
    // Finger-scroll deltas accumulated since the last pointer frame, and whether that axis reported a stop.
    double m_scrollDx = 0;
    double m_scrollDy = 0;
    bool m_stopX = false;
    bool m_stopY = false;
    uint32_t m_scrollTime = 0;
  };

} // namespace umbriel
