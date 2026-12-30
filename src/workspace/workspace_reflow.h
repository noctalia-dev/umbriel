#pragma once

#include "core/animated_value.h"
#include "core/monotonic_easing.h"
#include "layout/layout_motion.h"

#include <optional>
#include <utility>
#include <vector>

namespace umbriel {

  class AnimationClock;
  class PointerHold;
  class View;
  class Workspace;
  class WorkspaceSnapshots;

  // Carries a workspace's tiles from the boxes on screen to the ones an arrange gave them, all on shared timelines so
  // they never cross. A reflow that resizes shown tiles first waits, frozen, until their clients have redrawn. Views
  // it holds leave through one of detach(), release() and finish().
  class WorkspaceReflow {
  public:
    WorkspaceReflow(
        Workspace& workspace, WorkspaceSnapshots& snapshots, const PointerHold& hold, const AnimationClock& clock
    )
        : m_workspace(workspace), m_snapshots(snapshots), m_hold(hold), m_clock(clock) {}

    WorkspaceReflow(const WorkspaceReflow&) = delete;
    WorkspaceReflow& operator=(const WorkspaceReflow&) = delete;

    // Ends an arrange, however it returns. Held close snapshots outlive it only while its tiles wait for their clients.
    // Focus chrome deferred for it lands now, except on the members it froze.
    class ArrangeScope {
    public:
      explicit ArrangeScope(WorkspaceReflow& reflow) : m_reflow(reflow) {}
      ArrangeScope(const ArrangeScope&) = delete;
      ArrangeScope& operator=(const ArrangeScope&) = delete;
      ~ArrangeScope() { m_reflow.arrangeEnded(); }

    private:
      WorkspaceReflow& m_reflow;
    };

    // Snap or animate every tiled member of the layout into its slot from wherever it is presented now.
    // `releasedScrollOffset` is how far a scroll of the strip had shifted what is drawn from its nodes.
    void start(const wlr_box& usable, bool animate, double releasedScrollOffset);
    // Advances the motion; true while it is still running.
    bool tick(double nowMsec);
    // Ends a motion held for its clients as soon as the last of them has answered, on the commit that answered it.
    void releaseAnswered();

    // `view` left the layout: it stops waiting, freezing or moving with the others, and shows itself as it is.
    void detach(View* view);
    // Drop `view` from the running motion without touching its presentation; the caller now owns its box.
    void release(const View* view);
    // Lets go of every view where it is.
    void finish();

    bool waiting() const { return m_waiting; }
    // The size half of the running motion, while windows_resize animates it.
    bool resizing() const { return m_size.value.animating(); }
    bool active() const { return m_waiting || m_position.value.animating() || !m_moving.empty(); }
    // The running motion's progress, for the windows_move shader; null when no motion runs.
    const AnimatedValue* progress() const { return m_position.value.animating() ? &m_position.value : nullptr; }

    // Focus is about to move with a layout change: to an opening tile, or away from a closing one. Members keep drawing
    // the focus they show now until the next arrange ends; a member that arrange freezes for its clients keeps it until
    // the switch, so focus lands with the new layout.
    void deferFocusChrome() { m_focusChromeDeferred = true; }
    // Whether `view` records focus changes instead of drawing them; see deferFocusChrome.
    bool defersFocusChrome(const View* view) const;

  private:
    // A tile on its way from one box to another.
    struct Entry {
      View* view = nullptr;
      wlr_box from{};
      wlr_box to{};
      std::optional<wlr_fbox> presentedFrom;
      float direction = 1.0F;

      wlr_fbox start() const;
    };
    struct Member {
      Entry entry;
      // It has no box on screen to leave: it appears in its slot instead of moving there.
      bool opening = false;
    };
    // An opening tile kept hidden until the wait it is part of ends.
    struct Opener {
      View* view = nullptr;
      wlr_box box{};
    };
    // A 0 to 1 timeline. One restarted mid-flight with a spring carries the members' speed and runs the physics solver,
    // whose value is the progress itself rather than a curve over time.
    struct Timeline {
      AnimatedValue value;
      MonotonicEasing curve;
      bool physics = false;

      void start(int durationMs, const AnimationCurve& animation, double speed);
      void rest(double at);
      double position() const;
    };

    void arrangeEnded();
    // Draw the focus each member was given while deferred, except where it is still deferred.
    void applyDeferredFocusChrome();

    std::vector<Member> collectMembers(const wlr_box& usable, double releasedScrollOffset);
    bool resizesAlready(const View* view) const;
    // Whether the reflow has to wait for clients before it can show its result.
    bool mustWait(const std::vector<Member>& members, const std::vector<Entry>& moving) const;
    // Shows the opening members in their slots, or keeps them hidden while the reflow waits. Returns those shown.
    std::vector<View*> admitOpeners(const std::vector<Member>& members, bool wait);
    // Whether the running motion already takes the same views to the same boxes.
    bool headsFor(const std::vector<Entry>& moving) const;
    // Marks the members that pass over others on their way.
    std::vector<bool> passingOver(const std::vector<Entry>& moving) const;
    void beginWait(std::vector<Entry> moving, bool animateAfter);
    void beginMotion(std::vector<Entry> moving);
    void presentStart(const std::vector<bool>& raise, const std::vector<View*>& shownOpeners);
    // Replaces a member's live surface with a copy of it, for as long as the wait lasts.
    void freeze(const Entry& entry);

    void startTimelines(double positionSpeed, double sizeSpeed);
    bool answered() const;
    bool openerAlive(const View* view) const;
    // The frozen frames go and the openers appear; the members move from their held boxes, or land on the next tick.
    void endWait();
    void thaw();
    // Every member keeps its size along the axis, so they all move by whole displacements.
    PureMove pureMove() const;
    void presentAt(const Entry& entry, const wlr_fbox& box, PureMove pure);

    Workspace& m_workspace;
    WorkspaceSnapshots& m_snapshots;
    const PointerHold& m_hold;
    const AnimationClock& m_clock;

    // windows_move drives position and windows_resize size; the motion runs until both have settled.
    Timeline m_position;
    Timeline m_size;
    std::vector<Entry> m_moving;

    // The timelines have not started yet, because a resized member's or an opener's client has not redrawn at its
    // new size. m_waitStart is the animation clock at the first held frame. m_animateAfterWait starts windows_move
    // and windows_resize from the held boxes once the wait ends, instead of switching in one frame.
    bool m_waiting = false;
    bool m_animateAfterWait = false;
    std::optional<double> m_waitStart;
    double m_pendingPositionSpeed = 0.0;
    double m_pendingSizeSpeed = 0.0;
    std::vector<Opener> m_openers;
    std::vector<const View*> m_frozen;

    // See deferFocusChrome; cleared by the arrange that ends it.
    bool m_focusChromeDeferred = false;
  };

} // namespace umbriel
