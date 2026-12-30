#include "workspace/workspace_reflow.h"

#include "config/config.h"
#include "config/store.h"
#include "core/animation_clock.h"
#include "layout/layout.h"
#include "scene/desktop_output.h"
#include "scene/update_batch.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/tile_projection.h"
#include "workspace/workspace.h"
#include "workspace/workspace_snapshots.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace umbriel {

  namespace {
    // Longest a resizing reflow holds for its clients' redraw before it moves on without them.
    constexpr double kRedrawWaitMs = 150.0;
    constexpr int kResizeAnimationThresholdPx = 10;

    bool sameBox(const wlr_box& a, const wlr_box& b) {
      return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }

    wlr_fbox fractional(const wlr_box& box) {
      return {
          .x = static_cast<double>(box.x),
          .y = static_cast<double>(box.y),
          .width = static_cast<double>(box.width),
          .height = static_cast<double>(box.height),
      };
    }

    bool significantResize(const wlr_box& from, const wlr_box& to) {
      return std::max(std::abs(to.width - from.width), std::abs(to.height - from.height)) > kResizeAnimationThresholdPx;
    }

    float motionDirection(const wlr_box& from, const wlr_box& to) {
      for (const int delta : {to.x - from.x, to.y - from.y, to.width - from.width}) {
        if (delta != 0) {
          return delta < 0 ? -1.0F : 1.0F;
        }
      }
      return 1.0F;
    }

    // Squared distance a member's centre travels, in quarter pixels so no rounding is needed.
    long travelSquared(const wlr_box& from, const wlr_box& to) {
      const long dx = (2L * to.x + to.width) - (2L * from.x + from.width);
      const long dy = (2L * to.y + to.height) - (2L * from.y + from.height);
      return dx * dx + dy * dy;
    }

    enum class MotionHalf : uint8_t { Position, Size };

    // The progress speed, per second, at which a restarted motion keeps its members moving as fast as they were: the
    // least-squares fit of every member's current edge velocity onto its new span. Only members present in both
    // motions count; 0 when nothing carries over.
    template <typename Entries>
    double carriedSpeed(const Entries& previous, const Entries& next, const AnimatedValue& running, MotionHalf half) {
      const double previousSpeed = running.animating() ? running.velocity() : 0.0;
      if (previousSpeed == 0.0 || !std::isfinite(previousSpeed)) {
        return 0.0;
      }
      const auto span = [half](const auto& entry) {
        const wlr_fbox start = entry.start();
        return half == MotionHalf::Size
            ? std::array<double, 2>{entry.to.width - start.width, entry.to.height - start.height}
            : std::array<double, 2>{entry.to.x - start.x, entry.to.y - start.y};
      };
      double along = 0.0;
      double squared = 0.0;
      for (const auto& entry : next) {
        const auto old =
            std::ranges::find_if(previous, [&entry](const auto& candidate) { return candidate.view == entry.view; });
        if (old == previous.end()) {
          continue;
        }
        const std::array<double, 2> oldSpan = span(*old);
        const std::array<double, 2> newSpan = span(entry);
        for (size_t axis = 0; axis < 2; ++axis) {
          along += oldSpan[axis] * previousSpeed * newSpan[axis];
          squared += newSpan[axis] * newSpan[axis];
        }
      }
      return squared > 0.0 ? along / squared : 0.0;
    }
  } // namespace

  wlr_fbox WorkspaceReflow::Entry::start() const { return presentedFrom ? *presentedFrom : fractional(from); }

  // Starts from the carried speed when the curve is a spring that can use one.
  void WorkspaceReflow::Timeline::start(int durationMs, const AnimationCurve& animation, double speed) {
    value.snap(0.0);
    physics = animation.easing == Easing::Spring && speed > 0.0;
    if (physics) {
      value.settleSpring(1.0, animation.spring, speed);
    } else {
      value.retarget(1.0, durationMs, animation);
    }
    curve.reset(animation);
  }

  void WorkspaceReflow::Timeline::rest(double at) {
    value.snap(at);
    physics = false;
  }

  double WorkspaceReflow::Timeline::position() const {
    return physics ? std::clamp(value.current(), 0.0, 1.0) : curve.value(value.progress());
  }

  bool WorkspaceReflow::defersFocusChrome(const View* view) const {
    return (m_focusChromeDeferred && m_workspace.layout().columnOf(view) >= 0)
        || (m_waiting && std::ranges::contains(m_frozen, view));
  }

  void WorkspaceReflow::applyDeferredFocusChrome() {
    for (View* view : m_workspace.allViews()) {
      if (!defersFocusChrome(view)) {
        view->focusChrome().applyDeferredFocus();
      }
    }
  }

  void WorkspaceReflow::arrangeEnded() {
    m_focusChromeDeferred = false;
    applyDeferredFocusChrome();
    if (!m_waiting) {
      m_snapshots.releaseHeld();
    }
  }

  std::vector<WorkspaceReflow::Member>
  WorkspaceReflow::collectMembers(const wlr_box& usable, double releasedScrollOffset) {
    const bool verticalScroll = m_workspace.scrollingVertical();
    std::vector<Member> members;
    for (View* view : m_workspace.allViews()) {
      if (!view->mapped()
          || !view->placement().tiled()
          || view->role().scheduledFullscreen()
          || m_workspace.layout().columnOf(view) < 0) {
        continue;
      }
      const wlr_box slot = m_workspace.projection().tiledBox(view, usable);
      // Read before setLayoutTarget: an opener has no placement yet, whatever box its map commit presented at the
      // node's default origin.
      const wlr_box& presented = view->presentation().box();
      const bool positioned = view->motion().positioned() && presented.width > 0 && presented.height > 0;
      const bool opening = !positioned || view->fade().tiledOpeningDeferred();
      std::optional<wlr_fbox> presentedFrom = view->presentation().tiledMotionBox();
      view->motion().setLayoutTarget(slot.x, slot.y);
      if (!m_workspace.presents(*view) || slot.width <= 0 || slot.height <= 0) {
        release(view);
        view->presentation().endLayoutMotion();
        view->presentation().presentTiledBox(slot);
        continue;
      }
      if (!positioned) {
        members.push_back({.entry = {.view = view, .from = {}, .to = slot, .presentedFrom = {}}, .opening = opening});
        continue;
      }
      wlr_box from{
          .x = view->motion().layoutX(),
          .y = view->motion().layoutY(),
          .width = presented.width,
          .height = presented.height
      };
      if (releasedScrollOffset != 0.0) {
        wlr_fbox shifted = presentedFrom ? *presentedFrom : fractional(from);
        (verticalScroll ? shifted.y : shifted.x) += releasedScrollOffset;
        presentedFrom = shifted;
      }
      if (presentedFrom) {
        from = {
            .x = static_cast<int>(std::lround(presentedFrom->x)),
            .y = static_cast<int>(std::lround(presentedFrom->y)),
            .width = static_cast<int>(std::lround(presentedFrom->width)),
            .height = static_cast<int>(std::lround(presentedFrom->height)),
        };
      }
      members.push_back({
          .entry =
              {.view = view,
               .from = from,
               .to = slot,
               .presentedFrom = presentedFrom,
               .direction = motionDirection(from, slot)},
          .opening = opening,
      });
    }
    return members;
  }

  bool WorkspaceReflow::resizesAlready(const View* view) const {
    return m_size.value.animating() && std::ranges::any_of(m_moving, [view](const Entry& entry) {
             return entry.view == view && (entry.from.width != entry.to.width || entry.from.height != entry.to.height);
           });
  }

  // A reflow that resizes shown members, or admits an opener whose first frame does not fit its slot while its slot's
  // configure is still unanswered, is held: members keep their frames (frozen when resized) and openers stay hidden
  // until every client involved has answered, then the motion starts from the held boxes, or lands in one frame
  // without windows_move. A hidden tab's redraw is not seen, and an opener that already answered with a size of its
  // own shows at once, centered in its slot. A member whose resize is still animating already shows a stretched
  // frame, so it bends from there instead of holding again, and steps that outpace its client's redraw (a held resize
  // key) keep it moving.
  bool WorkspaceReflow::mustWait(const std::vector<Member>& members, const std::vector<Entry>& moving) const {
    return std::ranges::any_of(
               moving,
               [this](const Entry& entry) {
                 return !entry.view->presentationSuppressed()
                     && !resizesAlready(entry.view)
                     && significantResize(entry.from, entry.to);
               }
           )
        || std::ranges::any_of(members, [](const Member& member) {
             const View& view = *member.entry.view;
             const wlr_box& slot = member.entry.to;
             const wlr_box drawn = view.presentation().contentBox();
             const SurfaceSize scheduled = view.role().scheduledSize();
             const bool unanswered = !view.role().configureAcknowledged()
                 || scheduled.width != slot.width
                 || scheduled.height != slot.height;
             return member.opening && unanswered && (drawn.width != slot.width || drawn.height != slot.height);
           });
  }

  // A fresh map starts windows_in in its final slot on the same tick established members begin windows_move. The
  // opener never joins the geometry motion, so its box is never interpolated, and the reflow it causes does not run
  // ahead of it. View::handleMap only hides it until this arrange places it. A member that merely rejoins the layout,
  // from floating or from another workspace, keeps whatever it is already showing.
  std::vector<View*> WorkspaceReflow::admitOpeners(const std::vector<Member>& members, bool wait) {
    std::vector<View*> shown;
    for (const Member& member : members) {
      if (!member.opening) {
        continue;
      }
      View* view = member.entry.view;
      // A held reflow hides its opener until the switch even without windows_in, which alone defers it at map: shown
      // under the frozen frames, its shadow and any part outside them would appear before the switch.
      if (wait) {
        view->fade().deferTiledOpening();
        std::erase_if(m_openers, [view](const Opener& held) { return held.view == view; });
        m_openers.push_back({.view = view, .box = member.entry.to});
        continue;
      }
      view->fade().resumeTiledOpening();
      view->presentation().endLayoutMotion();
      view->presentation().presentTiledBox(member.entry.to);
      // Lifecycle actors are overlays while established peers reflow underneath. Reassert that ordering on every
      // arrange because an older peer may have been raised for an interrupted rearrangement.
      view->stacking().raise();
      shown.push_back(view);
    }
    return shown;
  }

  bool WorkspaceReflow::headsFor(const std::vector<Entry>& moving) const {
    return (m_position.value.animating() || m_size.value.animating() || m_waiting)
        && !moving.empty()
        && std::ranges::equal(moving, m_moving, [](const Entry& next, const Entry& running) {
             return next.view == running.view && sameBox(next.to, running.to);
           });
  }

  // A pair of positioned members whose side relation changes cannot stay disjoint; the focused one passes over the
  // other, since it is the window the user acted on, and otherwise the one travelling farther.
  std::vector<bool> WorkspaceReflow::passingOver(const std::vector<Entry>& moving) const {
    const View* focused = m_workspace.focusedView();
    std::vector<bool> raise(moving.size(), false);
    for (size_t i = 0; i < moving.size(); ++i) {
      for (size_t j = i + 1; j < moving.size(); ++j) {
        const MotionBox a{moving[i].from, moving[i].to};
        const MotionBox b{moving[j].from, moving[j].to};
        if (keepsSeparation(a, b)) {
          continue;
        }
        if (moving[i].view == focused || moving[j].view == focused) {
          raise[moving[i].view == focused ? i : j] = true;
        } else {
          raise[travelSquared(a.from, a.to) > travelSquared(b.from, b.to) ? i : j] = true;
        }
      }
    }
    return raise;
  }

  void WorkspaceReflow::start(const wlr_box& usable, bool animate, double releasedScrollOffset) {
    const std::vector<Member> members = collectMembers(usable, releasedScrollOffset);
    const auto& animation = config().animation;
    const auto& move = animation.windowsMove;
    // An interactive resize steps with the pointer: it may hold a step for its clients, but never slides into one.
    const bool animateMove =
        animate && !m_hold.resizes(&m_workspace) && animation.enabled && move.enabled && move.durationMs > 0;

    std::vector<Entry> moving;
    std::vector<Entry> stable;
    for (const Member& member : members) {
      if (member.opening) {
        continue;
      }
      const wlr_fbox start = member.entry.start();
      const wlr_box& to = member.entry.to;
      const bool atRest = sameBox(member.entry.from, to)
          && start.x == to.x
          && start.y == to.y
          && start.width == to.width
          && start.height == to.height;
      (atRest ? stable : moving).push_back(member.entry);
    }

    const bool wait = animate && mustWait(members, moving);
    const std::vector<View*> shownOpeners = admitOpeners(members, wait);
    {
      const SceneUpdateBatch batch(m_workspace.tree()->node);
      for (const Entry& entry : stable) {
        // A client may still owe the buffer for a completed resize. Remove the view from any old motion, then retain
        // the compositor-owned endpoint until that exact configure and size have committed.
        release(entry.view);
        if (releasedScrollOffset != 0.0) {
          // The strip was drawn shifted from its nodes; let go exactly on its rest, the nodes still have to move there.
          entry.view->presentation().presentTiledBox(entry.to);
        }
        entry.view->presentation().completeLayoutMotion(entry.to);
        m_workspace.projection().sync(entry.view);
      }
    }

    // A running or held motion heading for the same layout keeps going; anything else restarts from the current boxes.
    if (releasedScrollOffset == 0.0 && headsFor(moving)) {
      return;
    }
    for (const Entry& running : m_moving) {
      if (std::ranges::none_of(moving, [&running](const Entry& entry) { return entry.view == running.view; })) {
        running.view->presentation().endLayoutMotion();
      }
    }
    const std::vector<bool> raise = passingOver(moving);
    if (!wait) {
      if (moving.empty()) {
        finish();
        return;
      }
      // Openers held by an earlier wait were resumed with the others above.
      m_openers.clear();
      if (!animateMove) {
        const SceneUpdateBatch batch(m_workspace.tree()->node);
        finish();
        for (const Member& member : members) {
          member.entry.view->presentation().presentTiledBox(member.entry.to);
        }
        return;
      }
      beginMotion(std::move(moving));
    } else {
      beginWait(std::move(moving), animateMove);
    }
    presentStart(raise, shownOpeners);
    wlr_output_schedule_frame(m_workspace.output()->wlr());
  }

  // An interrupted motion hands its speed to the next one, so repeated actions bend the motion instead of stopping
  // it and starting again from rest.
  void WorkspaceReflow::beginWait(std::vector<Entry> moving, bool animateAfter) {
    // Retargeting a held motion keeps its deadline, so steps that outpace a client's redraw cannot hold it forever.
    if (!m_waiting) {
      m_waitStart.reset();
    }
    m_pendingPositionSpeed = carriedSpeed(m_moving, moving, m_position.value, MotionHalf::Position);
    m_pendingSizeSpeed = carriedSpeed(m_moving, moving, m_size.value, MotionHalf::Size);
    m_moving = std::move(moving);
    m_position.rest(0.0);
    m_size.rest(0.0);
    m_waiting = true;
    m_animateAfterWait = animateAfter;
  }

  void WorkspaceReflow::beginMotion(std::vector<Entry> moving) {
    const double positionSpeed = carriedSpeed(m_moving, moving, m_position.value, MotionHalf::Position);
    const double sizeSpeed = carriedSpeed(m_moving, moving, m_size.value, MotionHalf::Size);
    // A motion that no longer waits still owes every frozen view its live frame back: the held snapshots go, and
    // the views they hid resume drawing, before the new timelines take over.
    if (m_waiting) {
      m_snapshots.releaseHeld();
      thaw();
    }
    m_moving = std::move(moving);
    m_waiting = false;
    m_pendingPositionSpeed = 0.0;
    m_pendingSizeSpeed = 0.0;
    startTimelines(positionSpeed, sizeSpeed);
    if (std::ranges::none_of(m_moving, [](const Entry& entry) { return significantResize(entry.from, entry.to); })) {
      m_size.rest(1.0);
    }
  }

  void WorkspaceReflow::freeze(const Entry& entry) {
    if (std::ranges::contains(m_frozen, entry.view)) {
      return;
    }
    const CloseSnapshotId id = entry.view->snapshots().captureHeld();
    if (id == kInvalidCloseSnapshot) {
      return;
    }
    m_snapshots.track(
        id, entry.view->presentation().box(), entry.view->sceneTree()->node.parent == m_workspace.viewLayer(true)
    );
    m_snapshots.hold(id);
    m_frozen.push_back(entry.view);
    // Hide the live view underneath the held snapshot so semi-transparent windows never double-composite.
    entry.view->effectBindings().setHeldSnapshotMasking(true);
  }

  void WorkspaceReflow::presentAt(const Entry& entry, const wlr_fbox& box, PureMove pure) {
    entry.view->presentation().presentTiledBox(
        box, pure.x ? std::optional<int>{entry.to.x} : std::nullopt,
        pure.y ? std::optional<int>{entry.to.y} : std::nullopt
    );
  }

  void WorkspaceReflow::presentStart(const std::vector<bool>& raise, const std::vector<View*>& shownOpeners) {
    const PureMove pure = m_waiting ? PureMove{.x = false, .y = false} : pureMove();
    View* focusedOnTop = nullptr;
    for (size_t i = 0; i < m_moving.size(); ++i) {
      const Entry& entry = m_moving[i];
      const bool heldResize = m_waiting && significantResize(entry.from, entry.to);
      entry.view->presentation().beginLayoutMotion(entry.direction);
      // Snapshot the view as it currently appears before presentTiledBox() updates presentation for the wait.
      if (heldResize) {
        freeze(entry);
      }
      if (heldResize && m_animateAfterWait && config().animation.windowsResize.enabled) {
        entry.view->effectBindings().beginResizeCrossfade();
      }
      presentAt(entry, entry.start(), pure);
      if (heldResize && m_animateAfterWait) {
        entry.view->effectBindings().sync();
      }
      if (raise[i] && entry.view == m_workspace.focusedView()) {
        focusedOnTop = entry.view;
      } else if (raise[i]) {
        entry.view->stacking().raise();
      }
    }
    // Raised last, so it also passes over every other window raised above.
    if (focusedOnTop != nullptr) {
      focusedOnTop->stacking().raise();
    }
    for (View* view : shownOpeners) {
      view->stacking().raise();
    }
  }

  PureMove WorkspaceReflow::pureMove() const {
    return {
        .x = std::ranges::all_of(m_moving, [](const Entry& entry) { return entry.start().width == entry.to.width; }),
        .y = std::ranges::all_of(m_moving, [](const Entry& entry) { return entry.start().height == entry.to.height; }),
    };
  }

  void WorkspaceReflow::startTimelines(double positionSpeed, double sizeSpeed) {
    const auto& move = config().animation.windowsMove;
    const auto& resize = config().animation.windowsResize;
    m_position.start(move.durationMs, move.curve, positionSpeed);
    // Without windows_resize the size lands at once while the position still moves.
    if (resize.enabled) {
      m_size.start(resize.durationMs, resize.curve, sizeSpeed);
    } else {
      m_size.rest(1.0);
    }
  }

  bool WorkspaceReflow::openerAlive(const View* view) const {
    return std::ranges::contains(m_workspace.allViews(), view)
        && view->mapped()
        && m_workspace.layout().columnOf(view) >= 0;
  }

  bool WorkspaceReflow::answered() const {
    const bool members = std::ranges::all_of(m_moving, [](const Entry& entry) {
      return entry.view->presentationSuppressed() || !entry.view->presentation().tiledSizeRequestPending();
    });
    // An opener only needs to have acknowledged its slot's configure: the commit carrying that acknowledgement is what
    // it shows, and one that keeps a size of its own is then drawn centered in its slot.
    return members && std::ranges::all_of(m_openers, [this](const Opener& opener) {
             return !openerAlive(opener.view) || opener.view->role().configureAcknowledged();
           });
  }

  void WorkspaceReflow::thaw() {
    m_frozen.clear();
    for (View* view : m_workspace.allViews()) {
      view->effectBindings().setHeldSnapshotMasking(false);
    }
    // A frozen frame showed its member's focus as it was; the live member takes the focus it was given meanwhile.
    applyDeferredFocusChrome();
    for (const Opener& opener : std::exchange(m_openers, {})) {
      if (!openerAlive(opener.view)) {
        continue;
      }
      opener.view->fade().resumeTiledOpening();
      opener.view->presentation().endLayoutMotion();
      opener.view->presentation().presentTiledBox(opener.box);
      opener.view->stacking().raise();
    }
  }

  void WorkspaceReflow::endWait() {
    m_waiting = false;
    m_waitStart.reset();
    m_snapshots.releaseHeld();
    thaw();
    if (!m_animateAfterWait || m_moving.empty()) {
      m_position.rest(1.0);
      m_size.rest(1.0);
      return;
    }
    startTimelines(std::exchange(m_pendingPositionSpeed, 0.0), std::exchange(m_pendingSizeSpeed, 0.0));
    // The windows_move effect binds to the running timeline, which only exists from here.
    for (const Entry& entry : m_moving) {
      entry.view->effectBindings().sync();
    }
  }

  void WorkspaceReflow::releaseAnswered() {
    if (!m_waiting || !answered()) {
      return;
    }
    endWait();
    const DesktopOutput* output = m_workspace.output();
    if (output == nullptr) {
      return;
    }
    if (!m_position.value.animating()) {
      // A switch without windows_move lands with the commit that answered, not on a later tick.
      (void)tick(static_cast<double>(m_clock.nowMsec()));
    }
    wlr_output_schedule_frame(output->wlr());
  }

  bool WorkspaceReflow::tick(double nowMsec) {
    if (m_waiting) {
      if (!m_waitStart) {
        m_waitStart = nowMsec;
      }
      if (!answered() && nowMsec - *m_waitStart < kRedrawWaitMs) {
        return true;
      }
      endWait();
    }
    const bool positionTicked = m_position.value.tick(nowMsec);
    const bool sizeTicked = m_size.value.tick(nowMsec);
    OutputGrid grid;
    if (const DesktopOutput* output = m_workspace.output()) {
      grid.box = output->layoutBox();
      grid.scale = output->wlr()->scale;
      wlr_output_transformed_resolution(output->wlr(), &grid.pixelWidth, &grid.pixelHeight);
    }
    // A carried-speed spring settles on its own solver; stop it once no member's pixel can change. One progress unit
    // spans each member's whole travel, so the longest travel sets the pixel scale.
    if (m_position.physics || m_size.physics) {
      double travel = 1.0;
      double resize = 1.0;
      for (const Entry& entry : m_moving) {
        const wlr_fbox start = entry.start();
        travel = std::max({travel, std::abs(entry.to.x - start.x), std::abs(entry.to.y - start.y)});
        resize = std::max({resize, std::abs(entry.to.width - start.width), std::abs(entry.to.height - start.height)});
      }
      // Allow for aligned endpoints and divide the rounding cell between the two
      // timelines, since the far edge combines both position and size movement.
      static_cast<void>(m_position.value.finishSpringTail(2.0 * (std::ceil((travel + 1.0) * grid.scale) + 1.0)));
      static_cast<void>(m_size.value.finishSpringTail(2.0 * (std::ceil((resize + 2.0) * grid.scale) + 2.0)));
    }
    const bool running = m_position.value.animating() || m_size.value.animating();
    if (!positionTicked && !sizeTicked && (running || m_moving.empty())) {
      return false;
    }

    const double position = m_position.position();
    const double size = m_size.value.animating() ? m_size.position() : 1.0;
    const PureMove pure = pureMove();
    const SceneUpdateBatch batch(m_workspace.tree()->node);
    for (const Entry& entry : m_moving) {
      if (!entry.view->mapped() || m_workspace.layout().columnOf(entry.view) < 0) {
        continue;
      }
      presentAt(
          entry,
          interpolatePresentationBox(
              {entry.from, entry.to}, position, size, grid, entry.presentedFrom ? &*entry.presentedFrom : nullptr, pure
          ),
          pure
      );
      if (m_size.value.animating()) {
        entry.view->effectBindings().sync();
      }
    }
    if (running) {
      return true;
    }
    for (const Entry& entry : std::exchange(m_moving, {})) {
      if (entry.view->mapped() && m_workspace.layout().columnOf(entry.view) >= 0) {
        entry.view->presentation().completeLayoutMotion(entry.to);
      } else {
        entry.view->presentation().endLayoutMotion();
      }
    }
    return false;
  }

  void WorkspaceReflow::detach(View* view) {
    release(view);
    std::erase_if(m_openers, [view](const Opener& opener) { return opener.view == view; });
    if (std::erase(m_frozen, view) > 0) {
      view->effectBindings().setHeldSnapshotMasking(false);
    }
    // Outside the layout it no longer waits for an arrange, and an opener held for one shows wherever it goes.
    view->focusChrome().applyDeferredFocus();
    view->fade().resumeTiledOpening();
    view->presentation().endLayoutMotion();
  }

  void WorkspaceReflow::release(const View* view) {
    std::erase_if(m_moving, [view](const Entry& entry) { return entry.view == view; });
  }

  void WorkspaceReflow::finish() {
    m_waiting = false;
    m_pendingPositionSpeed = 0.0;
    m_pendingSizeSpeed = 0.0;
    m_waitStart.reset();
    m_snapshots.releaseHeld();
    thaw();
    m_position.rest(1.0);
    m_size.rest(1.0);
    for (const Entry& entry : std::exchange(m_moving, {})) {
      entry.view->presentation().endLayoutMotion();
    }
  }

} // namespace umbriel
