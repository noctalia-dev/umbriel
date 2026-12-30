#pragma once

#include "core/animated_value.h"
#include "view/presentation.h"

#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class DesktopOutput;
  class Overview;
  class PointerHold;
  class StateEvents;
  class View;

  // Where the frame is and where it is going: the authoritative layout position, the animation towards it, and the
  // fraction of a pixel the scene node cannot carry.
  class ViewMotion {
  public:
    ViewMotion(View& view, StateEvents& events, Overview& overview, const PointerHold& hold);

    ViewMotion(const ViewMotion&) = delete;
    ViewMotion& operator=(const ViewMotion&) = delete;

    // Effective layout-coordinate content box, including ancestor presentation corrections.
    wlr_fbox presentedBox() const;
    void animateTo(int x, int y);
    void setPosition(int x, int y);
    // True once a placement has put the node somewhere; an unpositioned tile is opening and has no `from` box.
    bool positioned() const { return m_positioned; }
    // Record the authoritative layout slot origin without moving the node. An established view's workspace motion or an
    // opening lifecycle presentation carries the scene node there.
    void setLayoutTarget(int x, int y);
    // Where the frame is now in layout coordinates, mid-animation included, without the workspace slide offset. Frames
    // sit directly under trees anchored at the layout origin (a workspace tree moves only by its slide offset), so this
    // is the frame node's own position; an attached dialog's frame sits at an offset inside its parent's.
    int layoutX() const;
    int layoutY() const;
    // The authoritative layout position: where the window's slot is, not where its scene node happens to be
    // mid-animation. Workspace slides and arrange reflows move nodes without touching the animation targets, so window
    // listings that order by position must read these instead.
    int targetX() const;
    int targetY() const;
    // Track the pointer directly. Floating workspace moves also update the authoritative position; other drags keep
    // their layout target until release.
    void setDragPosition(int x, int y, bool updateTarget);
    void cancel();
    // Move the frame, and a lent shadow with it.
    void setScenePosition(
        double x, double y, std::optional<int> anchorX = std::nullopt, std::optional<int> anchorY = std::nullopt
    );
    // Shifts what is drawn now without moving the target, so the next motion starts from there.
    void shiftPresented(double dx, double dy);
    // Stores the fraction of a pixel the frame and its size are off by.
    void syncFractional();
    double fractionalX() const { return m_fractionalX; }
    double fractionalY() const { return m_fractionalY; }
    bool animating() const { return m_posX.animating() || m_posY.animating(); }
    void windowUnmapped() {
      cancel();
      m_positioned = false;
    }

    // One animation tick, in steps so that the size animation can share the pixel grid the position lands on.
    struct Grid {
      double pixelsPerUnit = 1.0;
      double originX = 0.0;
      double originY = 0.0;
    };
    struct SizeOrigins {
      ViewPresentation::PositionOrigins x;
      ViewPresentation::PositionOrigins y;
    };
    Grid grid(const DesktopOutput* output) const;
    SizeOrigins alignTo(const Grid& grid);
    // True when the frame moved.
    bool tick(double nowMsec, const Grid& grid);
    void settleOrigins(const Grid& grid, SizeOrigins& origins) const;

    const AnimatedValue& posX() const { return m_posX; }
    const AnimatedValue& posY() const { return m_posY; }

  private:
    View& m_view;
    StateEvents& m_events;
    Overview& m_overview;
    const PointerHold& m_hold;

    PositionPixelAlignment m_alignmentX;
    PositionPixelAlignment m_alignmentY;
    double m_fractionalX = 0;
    double m_fractionalY = 0;
    bool m_rigid = false;
    // False until the first setPosition/animateTo places the node; the initial
    // placement snaps (avoids animating from the default (0,0) world origin).
    bool m_positioned = false;
    AnimatedValue m_posX;
    AnimatedValue m_posY;
  };

} // namespace umbriel
