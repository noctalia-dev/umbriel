#include "check.h"
#include "input/gesture_physics.h"
#include "overview/drag_navigation.h"
#include "overview/navigation.h"

#include <cmath>
#include <cstdint>

using umbriel::GesturePhysics;
using umbriel::NavigationSource;
using umbriel::OverviewNavigation;

namespace {

  // The row a filmstrip release from row 0 lands on, the way the overview settles it at zoom 0.5: `travel` scroll units
  // in 10 ms events at `unitsPerSec`, a release sample 10 ms after the last one, then the projection rounded onto one
  // of six rows.
  int landingRow(double travel, double unitsPerSec) {
    OverviewNavigation nav;
    const int events = static_cast<int>(std::ceil(travel * 100.0 / unitsPerSec));
    uint32_t timeMsec = 10;
    for (int i = 0; i < events; ++i, timeMsec += 10) {
      nav.update(0, travel / events, timeMsec);
    }
    nav.update(0, 0, timeMsec);
    const double scale = OverviewNavigation::travelScale(1.0, 0.5, 1.0, OverviewNavigation::kScrollTravel.workspace);
    return GesturePhysics::stepTarget(nav.projectedPosition() * scale, 0, 5);
  }

} // namespace

UMBRIEL_TEST(diagonalInputLocksOnceAndRetainsInitialTravel) {
  OverviewNavigation nav;
  nav.update(7, 5, 10);
  CHECK_EQ(nav.axis(), OverviewNavigation::Axis::Pending);
  nav.update(7, 5, 20);
  CHECK_EQ(nav.axis(), OverviewNavigation::Axis::Horizontal);
  CHECK_EQ(nav.position(), 14.0);
  nav.update(-4, 100, 30);
  CHECK_EQ(nav.axis(), OverviewNavigation::Axis::Horizontal);
  CHECK_EQ(nav.position(), 10.0);
  nav.reset();
  nav.update(0, -20, 40);
  CHECK_EQ(nav.axis(), OverviewNavigation::Axis::Vertical);
  CHECK_EQ(nav.position(), -20.0);
}

UMBRIEL_TEST(releaseAfterPauseDoesNotRetainFlickVelocity) {
  OverviewNavigation nav;
  nav.update(0, 20, 100);
  nav.update(0, 20, 120);
  CHECK(nav.projectedPosition() > nav.position());
  nav.update(0, 0, 400);
  CHECK_EQ(nav.projectedPosition(), 40.0);
}

UMBRIEL_TEST(filmstripReleaseLandsByDistanceAndSpeedTogether) {
  // 0.625 of a row released gently settles on the next row, not the one after.
  CHECK_EQ(landingRow(250, 1000), 1);
  // The same distance flicked hard carries across several rows. The projection curve needs a release that is fast on
  // the accelerated scale gestures report, now that the projection is an S-curve over it rather than a linear one.
  CHECK(landingRow(250, 8000) > 2);
  // No release speed carries the filmstrip past its last row.
  CHECK_EQ(landingRow(1000, 20000), 5);
}

UMBRIEL_TEST(travelCoversOneStepWhateverTheScreenMeasures) {
  for (const auto source : {NavigationSource::Scroll, NavigationSource::Swipe}) {
    const auto travel = OverviewNavigation::travelFor(source);
    // One step of travel is one workspace, and at zoom 1 one viewport of strip on any screen.
    CHECK_EQ(OverviewNavigation::travelScale(1.0, 1.0, 1.0, travel.workspace) * travel.workspace, 1.0);
    for (const double extent : {720.0, 1280.0, 2160.0, 3840.0}) {
      const double scale = OverviewNavigation::travelScale(extent, 1.0, 1.0, travel.viewport);
      CHECK_NEAR(scale * travel.viewport, extent, 0.000001);
      // Half the factor, twice the travel for the same distance.
      CHECK_NEAR(OverviewNavigation::travelScale(extent, 1.0, 0.5, travel.viewport) * 2.0, scale, 0.000001);
    }
  }
  // Accelerated swipe deltas and unaccelerated scroll units are not the same distance.
  CHECK(
      OverviewNavigation::travelFor(NavigationSource::Swipe).workspace
      != OverviewNavigation::travelFor(NavigationSource::Scroll).workspace
  );
}

int main() { return RUN_TESTS(); }

using umbriel::DragNavigation;
UMBRIEL_TEST(dragWheelStepsFromVisiblePosition) {
  constexpr double stops[]{300, -40, 100, 100, 0};
  CHECK_EQ(DragNavigation::nextSnap(0, 1, stops), 100.0);
  CHECK_EQ(DragNavigation::nextSnap(100, 1, stops), 300.0);
  CHECK_EQ(DragNavigation::nextSnap(90, -1, stops), 0.0);
  CHECK_EQ(DragNavigation::nextSnap(0, -1, stops), -40.0);
  CHECK_EQ(DragNavigation::nextSnap(300, 1, stops), 300.0);
}

UMBRIEL_TEST(dragEdgeWaitsForExplicitRelease) {
  using O = umbriel::DragScrollOwner;
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Finger, 500, 100), false);
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Wheel, 500, 100), false);
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Idle, 99, 100), false);
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Idle, 100, 100), true);
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Idle, 0, 0), true);
  CHECK_EQ(DragNavigation::canAdvanceEdge(O::Edge, 0, 100), true);
}

UMBRIEL_TEST(dragEdgeUsesOutputDistance) {
  const auto v = [](double x) { return DragNavigation::edgeVelocity(x, 0, 1280, 30, 1500); };
  CHECK_EQ(v(0), -1500.0);
  CHECK_EQ(v(15), -375.0);
  CHECK_EQ(v(30), 0.0);
  CHECK_EQ(v(1249), 0.0);
  CHECK_EQ(v(1264), 375.0);
  CHECK_EQ(v(1279), 1500.0);
  CHECK_EQ(v(1279.75), 1500.0);
  CHECK_EQ(v(1280), 0.0);
  CHECK_EQ(std::abs(v(1274) - 1041.6666666667) < 1e-6, true);
  CHECK_EQ(DragNavigation::edgeVelocity(-100, -100, 20, 30, 1500), -1500.0);
  CHECK_EQ(DragNavigation::edgeVelocity(5, 0, 11, 30, 1500), 0.0);
  CHECK_EQ(DragNavigation::edgeVelocity(0, 0, 1280, 0, 1500), 0.0);
  const auto y = [](double position) { return DragNavigation::edgeVelocity(position, -720, 720, 30, 1500); };
  CHECK_EQ(y(-720), -1500.0);
  CHECK_EQ(y(-705), -375.0);
  CHECK_EQ(y(-16), 375.0);
  CHECK_EQ(y(-1), 1500.0);
  CHECK_EQ(y(-0.5), 1500.0);
  CHECK_EQ(y(-720.5), 0.0);
  CHECK_EQ(y(-712.5), -843.75);
  CHECK_EQ(y(-8.5), 843.75);
  CHECK_EQ(DragNavigation::edgeVelocity(0, 0, 0, 30, 1500), 0.0);
}
