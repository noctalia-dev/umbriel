#include "layout/strip_scroll.h"

#include "config/layout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  namespace {

    bool alwaysCenters(const StripGeometry& strip) {
      return strip.config().scrolling.centerFocused == CenterFocusedColumn::Always;
    }

  } // namespace

  bool StripScroll::setRest(double offset) {
    const double rest = std::round(offset);
    if (m_interactive) {
      m_releasedOffset = static_cast<double>(m_interactiveAnchor) - m_offset;
      m_interactive = false;
    }
    m_interactiveAnchor = static_cast<int>(rest);
    return std::exchange(m_offset, rest) != rest;
  }

  void StripScroll::set(double offset, bool centeredRest) {
    setRest(offset);
    m_centeredRest = centeredRest;
    m_policyCenteredRest = false;
  }

  void StripScroll::restore(double offset, bool centeredRest) {
    set(offset, centeredRest);
    m_lastFocusedColumn = -1;
    m_focusSide = FocusSide::None;
    m_removedFocusedColumn = -1;
    m_pendingRemovalReevaluate = false;
  }

  void StripScroll::setInteractive(double offset) {
    if (!m_interactive) {
      m_interactiveAnchor = static_cast<int>(std::lround(m_offset));
      m_interactive = true;
      m_releasedOffset = 0.0;
    }
    m_offset = offset;
    m_centeredRest = false;
    m_policyCenteredRest = false;
  }

  bool StripScroll::settle() {
    const bool wasInteractive = m_interactive;
    return setRest(m_offset) || wasInteractive;
  }

  int StripScroll::presentationBase() const {
    return m_interactive ? m_interactiveAnchor : static_cast<int>(std::lround(m_offset));
  }

  double StripScroll::presentationOffset() const {
    return (m_interactive ? static_cast<double>(m_interactiveAnchor) : std::round(m_offset)) - m_offset;
  }

  double StripScroll::consumeReleasedOffset() { return std::exchange(m_releasedOffset, 0.0); }

  void StripScroll::limitOverscroll(const StripGeometry& strip) {
    const auto viewport = static_cast<double>(strip.viewport());
    m_offset = std::clamp(m_offset, -viewport, static_cast<double>(strip.maxScroll()) + viewport);
  }

  std::array<double, 2> StripScroll::bounds(const StripGeometry& strip) const {
    double low = 0.0;
    auto high = static_cast<double>(strip.maxScroll());
    if (m_centeredRest && strip.count() > 0 && strip.viewport() > 0) {
      low = std::min(low, strip.centeredScroll(0));
      high = std::max(high, strip.centeredScroll(strip.count() - 1));
    }
    return {low, high};
  }

  void StripScroll::clamp(const StripGeometry& strip) {
    const auto [low, high] = bounds(strip);
    setRest(std::clamp(m_offset, low, high));
  }

  bool StripScroll::centerColumn(const StripGeometry& strip, int index) {
    if (!strip.contains(index) || strip.viewport() <= 0) {
      return false;
    }
    set(strip.centeredScroll(index), true);
    return true;
  }

  void StripScroll::reconcileFocusedColumn(const StripGeometry& strip, int index) {
    // A pannable column is read through scrolling; parking it in the middle would lose the pan.
    if (alwaysCenters(strip) && !strip.pans(index)) {
      centerColumn(strip, index);
      return;
    }
    m_centeredRest = false;
    ensureVisible(strip, index);
  }

  bool StripScroll::shouldCenter(const StripGeometry& strip, int index, FocusSide side) {
    switch (strip.config().scrolling.centerFocused) {
    case CenterFocusedColumn::Always:
      return !strip.pans(index);
    case CenterFocusedColumn::OnOverflow:
      return shouldCenterOnOverflow(strip, index, side);
    case CenterFocusedColumn::Never:
      break;
    }
    return false;
  }

  StripScroll::FocusSide StripScroll::focusSideFrom(const StripGeometry& strip, int index) const {
    if (m_lastFocusedColumn < 0 || m_lastFocusedColumn >= strip.count() || m_lastFocusedColumn == index) {
      return FocusSide::None;
    }
    return m_lastFocusedColumn > index ? FocusSide::FromRight : FocusSide::FromLeft;
  }

  // Centers the column focus is moving to when it and the column on the side focus came from cannot share the
  // viewport. The reference is the immediate neighbor, not the previously focused column, so a jump across the strip
  // is judged by the same pair spacing as a step.
  bool StripScroll::shouldCenterOnOverflow(const StripGeometry& strip, int index, FocusSide side) {
    // A pannable column overflows with every neighbor, so centering on overflow would fight the pan: it is always
    // read through scrolling, never parked in the middle.
    if (!strip.contains(index) || side == FocusSide::None || strip.pans(index)) {
      return false;
    }
    const int neighbor = focusNeighbor(strip, index, side);
    return neighbor != index && strip.pairOverflows(index, neighbor);
  }

  int StripScroll::focusNeighbor(const StripGeometry& strip, int index, FocusSide side) {
    return side == FocusSide::FromRight ? std::min(index + 1, strip.count() - 1) : std::max(index - 1, 0);
  }

  double StripScroll::revealTarget(const StripGeometry& strip, int index, bool center, bool force) const {
    if (!strip.contains(index) || strip.viewport() <= 0) {
      return m_offset;
    }
    const int x = strip.x(index);
    const int width = strip.width(index);
    const auto max = static_cast<double>(strip.maxScroll());
    // Any column wider than the viewport pans; only the fullscreen/maximize overhang keeps a single cover offset.
    const bool pan = strip.pans(index);

    if (width >= strip.viewport() && !pan) {
      // Fullscreen and maximize-to-edges overhang by the edge pads: the single offset covering the viewport.
      return std::clamp(strip.centeredScroll(index), 0.0, max);
    }
    if (center) {
      return strip.centeredScroll(index);
    }
    if (pan) {
      // A wide column pans instead of snapping to cover: keep where the user panned when the viewport already lies
      // inside it. A focus move lands the edge focus came from; without one, an overshoot springs back to the nearest
      // edge. The pan rule owns pannable columns even for a forced snap.
      const auto leading = static_cast<double>(x);
      const auto trailing = static_cast<double>(x + width - strip.viewport());
      if (m_offset >= leading && m_offset <= trailing) {
        return m_centeredRest ? m_offset : std::clamp(m_offset, 0.0, max);
      }
      switch (m_focusSide) {
      case FocusSide::FromRight:
        return std::clamp(trailing, 0.0, max);
      case FocusSide::FromLeft:
        return std::clamp(leading, 0.0, max);
      case FocusSide::None:
        break;
      }
      return std::clamp(m_offset, leading, trailing);
    }
    if (force) {
      return std::clamp(static_cast<double>(x), 0.0, max);
    }
    // Already fully on screen: never move the strip, including one parked past an edge on purpose (column-center
    // overshoots the range so edge columns can sit in the middle). A touchpad swipe that left the strip outside its
    // range springs back where the gesture ends, in Gestures::finishScroll.
    if (m_offset <= static_cast<double>(x) && m_offset >= static_cast<double>(x + width - strip.viewport())) {
      return m_centeredRest ? m_offset : std::clamp(m_offset, 0.0, max);
    }

    // Move by the shortest distance that reveals the whole column. A column entering from the right lands flush against
    // the right edge, while one entering from the left lands flush against the left edge. Do not reserve space for a
    // neighboring sliver after focus has moved.
    const double scroll =
        std::clamp(m_offset, static_cast<double>(x + width - strip.viewport()), static_cast<double>(x));
    return std::clamp(scroll, 0.0, max);
  }

  double StripScroll::travelToActivate(const StripGeometry& strip, int index) const {
    if (strip.viewport() <= 0) {
      return 0.0;
    }
    const bool centered = shouldCenter(strip, index, focusSideFrom(strip, index));
    return std::abs(revealTarget(strip, index, centered, false) - m_offset) / static_cast<double>(strip.viewport());
  }

  double StripScroll::hiddenLaneExtent(const StripGeometry& strip, int index) const {
    // The lane frees its bleed on both sides too. x() already includes the
    // leading one, so measure the hidden extent from where that bleed starts.
    const StripGeometry::Bleed bleed = strip.bleed(index);
    const auto span = static_cast<double>(bleed.before + strip.width(index) + strip.config().totalGap + bleed.after);
    const double hidden = m_offset - static_cast<double>(strip.x(index) - bleed.before);
    return std::clamp(hidden, 0.0, span);
  }

  void StripScroll::reveal(const StripGeometry& strip, int index, bool center, bool force) {
    const double target = revealTarget(strip, index, center, force);
    m_centeredRest = center || (m_centeredRest && target == m_offset);
    // A rest the user asked for with column-center outlives a re-judgment, so keep track of who asked for this one.
    m_policyCenteredRest = m_centeredRest && (center || m_policyCenteredRest);
    setRest(target);
  }

  void StripScroll::ensureVisible(const StripGeometry& strip, int index) {
    reveal(strip, index, alwaysCenters(strip) && !strip.pans(index));
  }

  void StripScroll::activateColumn(const StripGeometry& strip, int index, int previousIndex) {
    if (strip.contains(previousIndex) && previousIndex != index) {
      m_lastFocusedColumn = previousIndex;
    }
    m_focusSide = focusSideFrom(strip, index);
    reveal(strip, index, shouldCenter(strip, index, m_focusSide));
    if (index >= 0) {
      m_lastFocusedColumn = index;
    }
  }

  void StripScroll::reevaluateColumn(const StripGeometry& strip, int index) {
    applyCenteringPolicy(strip, index, false);
    if (strip.contains(index)) {
      m_lastFocusedColumn = index;
    }
  }

  // The pair is the one the last activation used, focus having not moved since; with none to remember, the column after
  // it stands in for the missing side.
  StripScroll::FocusSide StripScroll::reevaluationSide(const StripGeometry& strip, int index) const {
    if (m_focusSide != FocusSide::None) {
      return m_focusSide;
    }
    return index + 1 < strip.count() ? FocusSide::FromRight : FocusSide::FromLeft;
  }

  // `force` is snapVisible's: an extent change can leave the column parked where an ordinary reveal calls it visible.
  void StripScroll::applyCenteringPolicy(
      const StripGeometry& strip, int index, bool force, std::optional<bool> previousOverflow
  ) {
    if (!strip.contains(index)) {
      return;
    }
    const FocusSide side = reevaluationSide(strip, index);
    const bool center = shouldCenter(strip, index, side);
    // Keep the restored position unless the pair started or stopped fitting (see onOverflowRestoresAVisibleNeighbor).
    if (previousOverflow.has_value() && *previousOverflow == center) {
      return;
    }
    if (center) {
      reveal(strip, index, true);
      // Always centers by the user's standing choice, so only OnOverflow's centering is the policy's to take back.
      m_policyCenteredRest = strip.config().scrolling.centerFocused == CenterFocusedColumn::OnOverflow;
    } else if (
        strip.config().scrolling.centerFocused == CenterFocusedColumn::OnOverflow
        && m_policyCenteredRest
        // A pannable column never pairs up again, so its centering is not stale: undoing it here would jump past the
        // pan rule and lose the column off screen.
        && !strip.pans(index)
    ) {
      // The pair fits again, so a centering the policy made is stale. A plain fit would keep it, the column being fully
      // visible already: put the pair back at the edge it reads from, where the focus move left the strip.
      m_centeredRest = false;
      m_policyCenteredRest = false;
      setRest(strip.pairScroll(index, focusNeighbor(strip, index, side)));
    } else {
      reveal(strip, index, false, force);
    }
  }

  // A fullscreen or maximize-to-edges transition is a width change, so the snap judges it instead of only revealing it.
  void StripScroll::snapVisible(const StripGeometry& strip, int index) { applyCenteringPolicy(strip, index, true); }

  Column::StripRest StripScroll::restAround(const StripGeometry& strip, int index) const {
    const int x = strip.x(index);
    const double anchor = m_centeredRest ? strip.centeredScroll(index) : x;
    const auto policy = strip.config().scrolling.centerFocused;
    std::optional<bool> pairOverflowed;
    if (policy == CenterFocusedColumn::OnOverflow) {
      const bool overflow = shouldCenterOnOverflow(strip, index, reevaluationSide(strip, index));
      // Leave a manual column-center or a scroll away from an overflowing pair alone.
      if (m_centeredRest ? m_policyCenteredRest : !overflow) {
        pairOverflowed = overflow;
      }
    }
    return {
        .offset = m_offset - anchor,
        .centerFocused = policy,
        .centered = m_centeredRest,
        .pairOverflowed = pairOverflowed,
    };
  }

  void StripScroll::returnToRest(const StripGeometry& strip, int index, const Column::StripRest& rest) {
    // A policy change leaves a wide column's pan alone (see wideColumnKeepsItsPanWhenCenteringChangesDuringMaximize).
    if (rest.centerFocused != strip.config().scrolling.centerFocused && !strip.pans(index)) {
      snapVisible(strip, index);
      return;
    }
    const int x = strip.x(index);
    // A wide column can pan between the same two edges in reverse (see ensureVisibleKeepsAPannedWideColumn).
    const double anchor = rest.centered ? strip.centeredScroll(index) : x;
    const auto [low, high] =
        std::minmax({static_cast<double>(x), static_cast<double>(x + strip.width(index) - strip.viewport())});
    double scroll = std::clamp(anchor + rest.offset, low, high);
    if (!rest.centered) {
      scroll = std::clamp(scroll, 0.0, static_cast<double>(strip.maxScroll()));
    }
    set(scroll, rest.centered);
    if (rest.pairOverflowed.has_value()) {
      m_policyCenteredRest = rest.centered;
      applyCenteringPolicy(strip, index, false, rest.pairOverflowed);
    }
  }

  // The dying column is still in the layout here, so a reveal now would judge a pair containing the column about to
  // disappear. Forgetting the side is all that buys; the detach judges the pair on the geometry the removal leaves.
  void StripScroll::noteRemovalOfFocusedColumn(int index) {
    if (index < 0) {
      return;
    }
    m_removedFocusedColumn = index;
    m_focusSide = FocusSide::None;
    m_lastFocusedColumn = -1;
  }

  void StripScroll::columnRemoved(int index) {
    if (m_lastFocusedColumn > index) {
      --m_lastFocusedColumn;
    } else if (m_lastFocusedColumn == index) {
      m_lastFocusedColumn = -1;
    }
    if (m_removedFocusedColumn == index) {
      m_pendingRemovalReevaluate = true;
    }
  }

  void StripScroll::rowRemoved(int index) {
    // The stacked column stands, so no survivor inherits the side and the strip keeps its resting place.
    if (m_removedFocusedColumn == index) {
      m_removedFocusedColumn = -1;
    }
  }

  void StripScroll::reevaluateAfterRemoval(const StripGeometry& strip, int index) {
    if (!m_pendingRemovalReevaluate) {
      return;
    }
    // One-shot even when focus passed to a floating survivor, so a later unrelated removal cannot replay it.
    m_pendingRemovalReevaluate = false;
    const int removed = std::exchange(m_removedFocusedColumn, -1);
    if (index < 0) {
      return;
    }
    // The survivor inherits the side the removed column was on, as a focus move off that column would have had.
    m_focusSide = removed > index ? FocusSide::FromRight : FocusSide::FromLeft;
    reevaluateColumn(strip, index);
  }

} // namespace umbriel
