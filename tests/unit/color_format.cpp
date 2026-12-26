#include "output/color_format.h"

#include "check.h"

#include <drm_mode.h>
#include <span>
#include <string>
#include <vector>

using umbriel::ConnectorNameParts;
using umbriel::DrmConnectorInfo;
using umbriel::matchConnectorId;
using umbriel::normalizeColorFormatName;
using umbriel::parseConnectorName;

namespace {
  // A connector list shaped like an amdgpu card: two DisplayPorts, two
  // HDMI-As, one embedded panel, one virtual connector.
  std::vector<DrmConnectorInfo> sampleConnectors() {
    return {
        {31, DRM_MODE_CONNECTOR_DisplayPort, 1}, {32, DRM_MODE_CONNECTOR_DisplayPort, 2},
        {41, DRM_MODE_CONNECTOR_HDMIA, 1},       {42, DRM_MODE_CONNECTOR_HDMIA, 2},
        {57, DRM_MODE_CONNECTOR_eDP, 1},         {60, DRM_MODE_CONNECTOR_VIRTUAL, 7},
    };
  }
} // namespace

UMBRIEL_TEST(parseConnectorNameSplitsTypeAndNumber) {
  const ConnectorNameParts hdmi = parseConnectorName("HDMI-A-1");
  CHECK(hdmi.prefix == "HDMI-A");
  CHECK(hdmi.suffix == 1);

  const ConnectorNameParts dp = parseConnectorName("DP-12");
  CHECK(dp.prefix == "DP");
  CHECK(dp.suffix == 12);

  // A multi-word legacy type keeps its trailing number.
  const ConnectorNameParts din = parseConnectorName("9-pin DIN-1");
  CHECK(din.prefix == "9-pin DIN");
  CHECK(din.suffix == 1);

  CHECK(parseConnectorName("eDP-1").prefix == "eDP");

  // Names without a numeric tail carry no suffix.
  CHECK(parseConnectorName("XWAYLAND0").suffix == std::nullopt);
  CHECK(parseConnectorName("FOO-BAR").suffix == std::nullopt);
  CHECK(parseConnectorName("HDMI-A-").suffix == std::nullopt);
  CHECK(parseConnectorName("").suffix == std::nullopt);
}

UMBRIEL_TEST(matchConnectorIdSelectsTheUniqueConnector) {
  const std::vector<DrmConnectorInfo> connectors = sampleConnectors();

  CHECK(matchConnectorId("HDMI-A-1", connectors) == 41U);
  CHECK(matchConnectorId("HDMI-A-2", connectors) == 42U);
  CHECK(matchConnectorId("DP-1", connectors) == 31U);
  CHECK(matchConnectorId("DP-2", connectors) == 32U);
  CHECK(matchConnectorId("eDP-1", connectors) == 57U);
  CHECK(matchConnectorId("VIRTUAL-7", connectors) == 60U);

  // Case does not matter.
  CHECK(matchConnectorId("hdmi-a-1", connectors) == 41U);

  // An unknown type with a number unique on the card still matches.
  CHECK(matchConnectorId("FOO-7", connectors) == 60U);

  // An unknown type whose number is ambiguous matches nothing.
  CHECK(matchConnectorId("FOO-1", connectors) == std::nullopt);

  // A known type with several connectors and no number is ambiguous.
  CHECK(matchConnectorId("DP", connectors) == std::nullopt);
  CHECK(matchConnectorId("HDMI-A", connectors) == std::nullopt);

  // A type with a single connector matches an unnumbered name.
  CHECK(matchConnectorId("eDP", connectors) == 57U);

  // A known type the card does not have matches nothing.
  CHECK(matchConnectorId("WRITEBACK-1", connectors) == std::nullopt);

  // Nothing matches an empty connector list.
  CHECK(matchConnectorId("HDMI-A-1", std::span<const DrmConnectorInfo>{}) == std::nullopt);
}

UMBRIEL_TEST(normalizeColorFormatNameMatchesKernelEnumNames) {
  CHECK(normalizeColorFormatName("AUTO") == "auto");
  CHECK(normalizeColorFormatName("RGB") == "rgb");
  CHECK(normalizeColorFormatName("YUV 4:4:4") == "yuv444");
  CHECK(normalizeColorFormatName("yuv444") == "yuv444");
  CHECK(normalizeColorFormatName("YUV 4:2:2") == "yuv422");
  CHECK(normalizeColorFormatName("YUV 4:2:0") == "yuv420");
}

int main() { return RUN_TESTS(); }