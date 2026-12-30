#include "check.h"
#include "core/output_identity.h"
#include "output/greeter_layout.h"
#include "output/mode_selection.h"

// Pulls the C++ math headers in before `static` is defined away below.
#include <cmath> // IWYU pragma: keep
#include <drm_fourcc.h>

extern "C" {
// wlroots uses C99 array parameter syntax in headers included by wlr_output.h.
#define static
#include <wlr/types/wlr_output.h>
#undef static
}

using umbriel::colorChangeNeedsModeset;
using umbriel::liveModeMatches;
using umbriel::loginOutputMode;
using umbriel::outputCanAutoEnable;
using umbriel::outputEnableNeedsStaging;
using umbriel::OutputMode;
using umbriel::preferredFallbackMode;
using umbriel::selectOutputMode;

namespace {
  wlr_output_mode outputMode(int width, int height, int refresh, bool preferred = false) {
    return {
        .width = width,
        .height = height,
        .refresh = refresh,
        .preferred = preferred,
        .picture_aspect_ratio = WLR_OUTPUT_MODE_ASPECT_RATIO_NONE,
        .link = {},
    };
  }

  void addMode(wlr_output& output, wlr_output_mode& mode) { wl_list_insert(output.modes.prev, &mode.link); }
} // namespace

UMBRIEL_TEST(loginLayoutRequiresACompleteDisplayOnlySnapshot) {
  const std::string first = R"(
[[display]]
name = "DP-1"
monitor = "Panel"
enabled = true
width = 1920
height = 1080
refresh_mhz = 59940
scale = 1.25
transform = 1
x = -864
y = 0
)";
  const auto layout = umbriel::parseGreeterLayout(first);
  CHECK(
      layout
      && layout->size() == 1
      && layout->front().x == -864
      && layout->front().transform == 1
      && layout->front().refresh == 59940
      && layout->front().scale == 1.25
  );
  CHECK(!umbriel::parseGreeterLayout(first + first));
  CHECK(!umbriel::parseGreeterLayout(first + "[general]\nautostart = []"));
  CHECK(!umbriel::parseGreeterLayout(first + "unknown = true"));
  CHECK(!umbriel::parseGreeterLayout(first.substr(0, first.find("y = 0"))));
  CHECK(!umbriel::parseGreeterLayout(std::string(first).replace(first.find("true"), 4, "false")));
  CHECK(!umbriel::parseGreeterLayout(std::string(first).replace(first.find("1.25"), 4, "nan")));
  CHECK(!umbriel::parseGreeterLayout(std::string(first).replace(first.find("1.25"), 4, "5.0")));
}

UMBRIEL_TEST(loginWaitsForTheSavedLayoutBeforeShowingTheFirstFrame) {
  wlr_output output{};
  wl_list_init(&output.modes);
  auto boot = outputMode(1920, 1080, 60000, true);
  auto saved = outputMode(1920, 1080, 164917);
  addMode(output, boot);
  addMode(output, saved);
  output.enabled = true;
  output.width = boot.width;
  output.height = boot.height;
  output.scale = 1.0F;
  output.current_mode = &boot;
  const umbriel::OutputIdentity identity{"DP-2", "HP", "Panel", "42"};
  umbriel::GreeterLayout layout{
      {.name = "DP-2", .monitor = "HP Panel 42", .enabled = true, .width = 1920, .height = 1080, .refresh = 164917}
  };
  const auto head = umbriel::matchGreeterHead(layout, identity, &output);
  CHECK(head && head->mode == &saved && head->deferFirstFrame(output, {0, 0}));
  output.current_mode = &saved;
  CHECK(!head->deferFirstFrame(output, {0, 0}));
  layout.front().transform = WL_OUTPUT_TRANSFORM_90;
  CHECK(head->deferFirstFrame(output, {0, 0}));
  output.transform = WL_OUTPUT_TRANSFORM_90;
  CHECK(!head->deferFirstFrame(output, {0, 0}));
  layout.front().scale = 1.25;
  CHECK(head->deferFirstFrame(output, {0, 0}));
  output.scale = 1.25F;
  CHECK(!head->deferFirstFrame(output, {0, 0}));
  layout.front().x = -864;
  layout.front().y = 120;
  CHECK(head->deferFirstFrame(output, {0, 120}));
  CHECK(head->deferFirstFrame(output, {-864, 0}));
  CHECK(!head->deferFirstFrame(output, {-864, 120}));
  output.current_mode = &boot;
  output.enabled = false;
  CHECK(!head->deferFirstFrame(output, {0, 0}));
  output.enabled = true;
  layout.front().refresh = 165000;
  CHECK(!umbriel::matchGreeterHead(layout, identity, &output));
  layout.front().enabled = false;
  const auto off = umbriel::matchGreeterHead(layout, identity, &output);
  CHECK(off && off->mode == nullptr && off->deferFirstFrame(output, {0, 0}));
  layout.front().monitor = "HP Panel 43";
  CHECK(!umbriel::matchGreeterHead(layout, identity, &output));
}

UMBRIEL_TEST(loginRetainsAnAdvertisedLiveTimingWithPreferredFallback) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 60000, true);
  wlr_output_mode live = outputMode(2560, 1440, 165000);
  addMode(output, preferred);
  addMode(output, live);
  output.enabled = true;
  output.current_mode = &live;

  CHECK(loginOutputMode(&output) == &live);
  CHECK(preferredFallbackMode(&output, &live) == &preferred);
  output.enabled = false;
  CHECK(loginOutputMode(&output) == &preferred);
  output.enabled = true;
  wl_list_remove(&live.link);
  CHECK(loginOutputMode(&output) == &preferred);
  output.current_mode = nullptr;
  CHECK(loginOutputMode(&output) == &preferred);
  wl_list_remove(&preferred.link);
  CHECK(loginOutputMode(&output) == nullptr);
}

UMBRIEL_TEST(configuredResolutionSelectsClosestRefresh) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode lower = outputMode(5120, 1440, 119998, true);
  wlr_output_mode closest = outputMode(5120, 1440, 143987);
  addMode(output, lower);
  addMode(output, closest);

  const wlr_output_mode* selected = selectOutputMode(&output, OutputMode{5120, 1440, 144000});

  CHECK(selected == &closest);
  CHECK_EQ(selected->refresh, 143987);
}

UMBRIEL_TEST(unidentifiedOutputWithoutPreferredModeNeedsExplicitConfiguration) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode stale = outputMode(1920, 1080, 59994);
  addMode(output, stale);

  CHECK(!outputCanAutoEnable(&output));
}

UMBRIEL_TEST(preferredModeMakesUnconfiguredOutputSafeToEnable) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(1920, 1080, 60150, true);
  addMode(output, preferred);

  CHECK(outputCanAutoEnable(&output));
}

UMBRIEL_TEST(edidIdentityMakesUnconfiguredOutputSafeWithoutPreferredMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode mode = outputMode(1920, 1080, 60000);
  addMode(output, mode);
  char make[] = "Microstep";
  output.make = make;

  CHECK(outputCanAutoEnable(&output));
}

UMBRIEL_TEST(backendManagedOutputWithoutModesRemainsAutoEnabled) {
  wlr_output output{};
  wl_list_init(&output.modes);

  CHECK(outputCanAutoEnable(&output));
}

UMBRIEL_TEST(configuredResolutionWithoutRefreshPrefersMarkedMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode fastest = outputMode(2560, 1440, 165000);
  wlr_output_mode preferred = outputMode(2560, 1440, 59951, true);
  addMode(output, fastest);
  addMode(output, preferred);

  const wlr_output_mode* selected = selectOutputMode(&output, OutputMode{2560, 1440, 0});

  CHECK(selected == &preferred);
  CHECK_EQ(selected->refresh, 59951);
}

UMBRIEL_TEST(configuredResolutionWithoutRefreshUsesHighestUnmarkedMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode lower = outputMode(2560, 1440, 59951);
  wlr_output_mode highest = outputMode(2560, 1440, 119998);
  addMode(output, lower);
  addMode(output, highest);

  const wlr_output_mode* selected = selectOutputMode(&output, OutputMode{2560, 1440, 0});

  CHECK(selected == &highest);
  CHECK_EQ(selected->refresh, 119998);
}

// An unadvertised resolution stays a custom mode: the caller only leaves it behind once the commit fails.
UMBRIEL_TEST(unadvertisedResolutionSelectsNoAdvertisedMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 119998, true);
  addMode(output, preferred);

  CHECK(selectOutputMode(&output, OutputMode{5120, 1440, 143987}) == nullptr);
}

UMBRIEL_TEST(outputWithoutAdvertisedModesSelectsNoAdvertisedMode) {
  wlr_output output{};
  wl_list_init(&output.modes);

  CHECK(selectOutputMode(&output, OutputMode{1280, 720, 0}) == nullptr);
}

UMBRIEL_TEST(highRefreshRateTargetBreaksTiesByResolution) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(3840, 2160, 60000, true);
  wlr_output_mode smaller = outputMode(1920, 1080, 165000);
  wlr_output_mode larger = outputMode(2560, 1440, 165000);
  addMode(output, preferred);
  addMode(output, smaller);
  addMode(output, larger);

  OutputMode configured{};
  configured.target = umbriel::OutputModeTarget::HighRefreshRate;
  CHECK(selectOutputMode(&output, configured) == &larger);
}

// Neither resolution contains the other, so the larger pixel count wins regardless of list order.
UMBRIEL_TEST(highResolutionTargetComparesPixelCount) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode taller = outputMode(1920, 1200, 144000);
  wlr_output_mode wider = outputMode(2560, 1080, 60000);
  addMode(output, taller);
  addMode(output, wider);

  OutputMode configured{};
  configured.target = umbriel::OutputModeTarget::HighResolution;
  CHECK(selectOutputMode(&output, configured) == &wider);
}

UMBRIEL_TEST(highResolutionTargetPrefersFasterModeOverPreferredMark) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 60000, true);
  wlr_output_mode faster = outputMode(2560, 1440, 144000);
  addMode(output, preferred);
  addMode(output, faster);

  OutputMode configured{};
  configured.target = umbriel::OutputModeTarget::HighResolution;
  CHECK(selectOutputMode(&output, configured) == &faster);
}

UMBRIEL_TEST(failedCustomModeFallsBackToPreferredMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 119998, true);
  wlr_output_mode slower = outputMode(2560, 1440, 59951);
  addMode(output, preferred);
  addMode(output, slower);

  const wlr_output_mode* fallback = preferredFallbackMode(&output, nullptr);

  CHECK(fallback == &preferred);
  CHECK_EQ(fallback->refresh, 119998);
}

UMBRIEL_TEST(failedAdvertisedModeFallsBackToPreferredMode) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 119998, true);
  wlr_output_mode slower = outputMode(2560, 1440, 59951);
  addMode(output, preferred);
  addMode(output, slower);

  const wlr_output_mode* fallback = preferredFallbackMode(&output, &slower);

  CHECK(fallback == &preferred);
  CHECK_EQ(fallback->refresh, 119998);
}

// Retrying the mode that just failed would only fail again.
UMBRIEL_TEST(failedPreferredModeHasNoFallback) {
  wlr_output output{};
  wl_list_init(&output.modes);
  wlr_output_mode preferred = outputMode(2560, 1440, 119998, true);
  addMode(output, preferred);

  CHECK(preferredFallbackMode(&output, &preferred) == nullptr);
}

UMBRIEL_TEST(outputWithoutAdvertisedModesHasNoFallback) {
  wlr_output output{};
  wl_list_init(&output.modes);

  CHECK(preferredFallbackMode(&output, nullptr) == nullptr);
}

UMBRIEL_TEST(litOutputKeepsTheLiveModeItWouldStageAgain) {
  wlr_output output{};
  wlr_output_mode live = outputMode(2560, 1440, 143987, true);
  output.enabled = true;
  output.current_mode = &live;

  CHECK(liveModeMatches(output, &live));
}

UMBRIEL_TEST(litOutputModesetsToAnotherResolution) {
  wlr_output output{};
  wlr_output_mode live = outputMode(1920, 1080, 60000);
  wlr_output_mode wanted = outputMode(2560, 1440, 60000, true);
  output.enabled = true;
  output.current_mode = &live;

  CHECK(!liveModeMatches(output, &wanted));
}

UMBRIEL_TEST(litOutputModesetsToAnotherRefreshAtTheSameResolution) {
  wlr_output output{};
  wlr_output_mode live = outputMode(2560, 1440, 59951);
  wlr_output_mode wanted = outputMode(2560, 1440, 143987, true);
  output.enabled = true;
  output.current_mode = &live;

  CHECK(!liveModeMatches(output, &wanted));
}

UMBRIEL_TEST(unlitOutputModesetsEvenToItsLastMode) {
  wlr_output output{};
  wlr_output_mode last = outputMode(2560, 1440, 143987, true);
  output.enabled = false;
  output.current_mode = &last;

  CHECK(!liveModeMatches(output, &last));
}

UMBRIEL_TEST(litOutputThatStaysEnabledIsNotEnabledAgain) {
  wlr_output output{};
  output.enabled = true;

  CHECK(!outputEnableNeedsStaging(output, true));
}

UMBRIEL_TEST(unlitOutputIsEnabled) {
  wlr_output output{};
  output.enabled = false;

  CHECK(outputEnableNeedsStaging(output, true));
}

UMBRIEL_TEST(litOutputIsDisabled) {
  wlr_output output{};
  output.enabled = true;

  CHECK(outputEnableNeedsStaging(output, false));
}

UMBRIEL_TEST(tenBitFormatOnAnEightBitOutputNeedsAModeset) {
  wlr_output output{};
  output.render_format = DRM_FORMAT_XRGB8888;

  CHECK(colorChangeNeedsModeset(output, DRM_FORMAT_XRGB2101010, false));
}

UMBRIEL_TEST(enablingHdrAtTheSameFormatNeedsAModeset) {
  wlr_output output{};
  output.render_format = DRM_FORMAT_XBGR2101010;
  output.image_description = nullptr;

  CHECK(colorChangeNeedsModeset(output, DRM_FORMAT_XBGR2101010, true));
}

UMBRIEL_TEST(leavingHdrAtTheSameFormatNeedsAModeset) {
  wlr_output output{};
  wlr_output_image_description hdr{};
  output.render_format = DRM_FORMAT_XBGR2101010;
  output.image_description = &hdr;

  CHECK(colorChangeNeedsModeset(output, DRM_FORMAT_XBGR2101010, false));
}

UMBRIEL_TEST(sdrOutputKeepingItsFormatNeedsNoModeset) {
  wlr_output output{};
  output.render_format = DRM_FORMAT_XRGB8888;
  output.image_description = nullptr;

  CHECK(!colorChangeNeedsModeset(output, DRM_FORMAT_XRGB8888, false));
}

UMBRIEL_TEST(hdrOutputKeepingHdrAndItsFormatNeedsNoModeset) {
  wlr_output output{};
  wlr_output_image_description hdr{};
  output.render_format = DRM_FORMAT_XBGR2101010;
  output.image_description = &hdr;

  CHECK(!colorChangeNeedsModeset(output, DRM_FORMAT_XBGR2101010, true));
}

int main() { return RUN_TESTS(); }
