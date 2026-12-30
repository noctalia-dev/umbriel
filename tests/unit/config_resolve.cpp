#include "check.h"
#include "config/resolve.h"

#include <algorithm>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using umbriel::Config;
using umbriel::ContentType;
using umbriel::LayerRule;
using umbriel::LayoutMode;
using umbriel::OutputIdentity;
using umbriel::OutputRule;
using umbriel::SecurityContextRule;
using umbriel::VrrMode;
using umbriel::WindowRule;
using umbriel::WorkspaceConfig;

namespace {
  constexpr OutputIdentity identity(
      std::string_view connector, std::string_view make = {}, std::string_view model = {}, std::string_view serial = {}
  ) {
    return {.connector = connector, .make = make, .model = model, .serial = serial};
  }
} // namespace

UMBRIEL_TEST(globalLayoutUsesTheCallerOwnedConfig) {
  Config first;
  first.layout.gap = 11;
  first.appearance.borderWidth = 5;
  first.appearance.outerBorderWidth = 3;
  const umbriel::ResolvedLayoutConfig firstLayout = umbriel::resolveGlobalLayout(first);

  CHECK_EQ(firstLayout.gap, 11);
  CHECK_EQ(firstLayout.totalGap, 27);
  CHECK_EQ(firstLayout.edgePad, 19);
  CHECK_EQ(first.layoutGap(), firstLayout.totalGap);
  CHECK_EQ(first.layoutEdgePad(), firstLayout.edgePad);
  CHECK(!firstLayout.dwindle.preserveSplit);

  Config second;
  second.layout.gap = 4;
  second.appearance.borderWidth = 1;
  second.appearance.outerBorderWidth = 0;
  const umbriel::ResolvedLayoutConfig secondLayout = umbriel::resolveGlobalLayout(second);

  CHECK_EQ(secondLayout.totalGap, 6);
  CHECK_EQ(secondLayout.edgePad, 5);
  CHECK(firstLayout != secondLayout);
}

UMBRIEL_TEST(tabBarGapFollowsTheWorkspaceGapUnlessSet) {
  Config config;
  WorkspaceConfig wide;
  wide.name = "wide";
  wide.layout.gap = 30;
  config.workspaceRules.push_back(std::move(wide));
  CHECK_EQ(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "wide", 0).tabs.barGap, 30);

  config.appearance.tabBar.gap = 0;
  CHECK_EQ(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "wide", 0).tabs.barGap, 0);
}

UMBRIEL_TEST(workspaceCaptureProtectionIsAdditiveAndDistinguishesNamesFromPositions) {
  Config config;
  WorkspaceConfig named;
  named.name = "private";
  named.blockCapture = true;
  WorkspaceConfig numericName;
  numericName.name = "2";
  numericName.blockCapture = true;
  WorkspaceConfig publicPosition;
  publicPosition.index = 1;
  publicPosition.blockCapture = false;
  WorkspaceConfig privatePosition;
  privatePosition.output = "DP-1";
  privatePosition.index = 3;
  privatePosition.blockCapture = true;
  config.workspaceRules = {named, numericName, publicPosition, privatePosition};
  const auto left = identity("DP-1");
  const auto right = identity("DP-2");
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, "private", 0, &left));
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, "private", 0));
  CHECK(!umbriel::resolveWorkspaceCaptureBlocked(config, "Private", 0, &left));
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, "2", 0, &left));
  CHECK(!umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 1, &left));
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 2, &left));
  CHECK(!umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 2, &right));
  CHECK(!umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 2));
  config.workspaceRules.back().output = "Dell Panel serial";
  const auto panel = identity("DP-2", "Dell", "Panel", "serial");
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 2, &panel));
  config.workspaceRules.back().output.clear();
  CHECK(umbriel::resolveWorkspaceCaptureBlocked(config, std::nullopt, 2, &right));
}

UMBRIEL_TEST(workspaceOverridesApplyGlobalThenOutputSpecificRules) {
  Config config;
  config.layout.gap = 8;
  config.layout.struts = {.left = 1, .right = 2, .top = 3, .bottom = 4};
  config.appearance.borderWidth = 2;
  config.layout.master.position = umbriel::MasterPosition::Right;
  config.layout.master.defaultWidthFraction = 0.58;
  config.layout.master.newOnTop = false;
  config.layout.dwindle.preserveSplit = true;
  config.layout.clientMaximize = umbriel::ClientMaximize::Edges;

  WorkspaceConfig global;
  global.name = "dev";
  global.layout.gap = 12;
  global.layout.struts.left = 10;
  global.layout.struts.top = 30;
  global.layout.scrolling.defaultExtentFraction = 0.6;
  global.layout.master.defaultWidthFraction = 0.6;
  global.layout.master.newOnTop = true;
  global.layout.dwindle.preserveSplit = false;
  config.workspaceRules.push_back(std::move(global));

  // Index-based rule scoped to DP-1 overrides global named rule on DP-1.
  WorkspaceConfig dpOne;
  dpOne.index = 1;
  dpOne.output = "DP-1";
  dpOne.layout.gap = 20;
  dpOne.layout.struts.right = 20;
  dpOne.layout.mode = LayoutMode::Dwindle;
  dpOne.layout.master.position = umbriel::MasterPosition::Left;
  dpOne.layout.master.defaultWidthFraction = 0.7;
  dpOne.layout.master.newOnTop = false;
  dpOne.layout.dwindle.preserveSplit = true;
  dpOne.layout.clientMaximize = umbriel::ClientMaximize::Column;
  config.workspaceRules.push_back(std::move(dpOne));

  WorkspaceConfig dpTwo;
  dpTwo.index = 1;
  dpTwo.output = "DP-2";
  dpTwo.layout.gap = 30;
  config.workspaceRules.push_back(std::move(dpTwo));

  const auto onDpOne = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0);
  CHECK(onDpOne.mode == LayoutMode::Dwindle);
  CHECK_EQ(onDpOne.gap, 20);
  CHECK_EQ(onDpOne.totalGap, 24);
  CHECK_EQ(onDpOne.edgePad, 22);
  CHECK_EQ(onDpOne.struts.left, 10);
  CHECK_EQ(onDpOne.struts.right, 20);
  CHECK_EQ(onDpOne.struts.top, 30);
  CHECK_EQ(onDpOne.struts.bottom, 4);
  CHECK(onDpOne.scrolling.defaultExtentFraction.has_value());
  CHECK_EQ(*onDpOne.scrolling.defaultExtentFraction, 0.6);
  CHECK(onDpOne.master.position == umbriel::MasterPosition::Left);
  CHECK_EQ(onDpOne.master.defaultWidthFraction, 0.7);
  CHECK(!onDpOne.master.newOnTop);
  CHECK(onDpOne.dwindle.preserveSplit);
  CHECK(onDpOne.clientMaximize == umbriel::ClientMaximize::Column);

  const auto onDpTwo = umbriel::resolveWorkspaceLayout(config, identity("DP-2"), "dev", 0);
  CHECK(onDpTwo.mode == LayoutMode::Scrolling);
  CHECK_EQ(onDpTwo.gap, 30);
  CHECK_EQ(onDpTwo.struts.left, 10);
  CHECK_EQ(onDpTwo.struts.right, 2);
  CHECK_EQ(onDpTwo.struts.top, 30);
  CHECK_EQ(onDpTwo.struts.bottom, 4);
  CHECK(onDpTwo.scrolling.defaultExtentFraction.has_value());
  CHECK_EQ(*onDpTwo.scrolling.defaultExtentFraction, 0.6);
  CHECK(onDpTwo.master.position == umbriel::MasterPosition::Right);
  CHECK_EQ(onDpTwo.master.defaultWidthFraction, 0.6);
  CHECK(onDpTwo.master.newOnTop);
  CHECK(!onDpTwo.dwindle.preserveSplit);
  CHECK(onDpTwo.clientMaximize == umbriel::ClientMaximize::Edges);

  const auto elsewhere = umbriel::resolveWorkspaceLayout(config, identity("HDMI-A-1"), "dev", 0);
  CHECK_EQ(elsewhere.gap, 12);
  CHECK_EQ(elsewhere.struts.left, 10);
  CHECK_EQ(elsewhere.struts.right, 2);
  CHECK_EQ(elsewhere.struts.top, 30);
  CHECK_EQ(elsewhere.struts.bottom, 4);
  CHECK(elsewhere.scrolling.defaultExtentFraction.has_value());
  CHECK_EQ(*elsewhere.scrolling.defaultExtentFraction, 0.6);
  CHECK(elsewhere.master.position == umbriel::MasterPosition::Right);
  CHECK_EQ(elsewhere.master.defaultWidthFraction, 0.6);
  CHECK(elsewhere.master.newOnTop);
  CHECK(!elsewhere.dwindle.preserveSplit);
}

UMBRIEL_TEST(outputScrollingDefaultPrecedesWorkspaceRulesAndFollowsGlobalLayout) {
  Config config;
  config.layout.scrolling.defaultExtentFraction = 0.2;

  OutputRule output;
  output.name = "DP-1";
  output.layout.scrolling.defaultExtentFraction = 0.3;
  config.outputs.push_back(std::move(output));

  WorkspaceConfig globalWorkspace;
  globalWorkspace.name = "dev";
  globalWorkspace.layout.scrolling.defaultExtentFraction = 0.4;
  config.workspaceRules.push_back(std::move(globalWorkspace));

  WorkspaceConfig outputWorkspace;
  outputWorkspace.index = 1;
  outputWorkspace.output = "DP-1";
  outputWorkspace.layout.scrolling.defaultExtentFraction = 0.5;
  config.workspaceRules.push_back(std::move(outputWorkspace));
  const auto outputSpecific = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0);
  CHECK_EQ(*outputSpecific.scrolling.defaultExtentFraction, 0.5);

  const auto outputDefault = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "chat", 1);
  CHECK_EQ(*outputDefault.scrolling.defaultExtentFraction, 0.3);

  const auto workspaceDefault = umbriel::resolveWorkspaceLayout(config, identity("DP-2"), "dev", 0);
  CHECK_EQ(*workspaceDefault.scrolling.defaultExtentFraction, 0.4);

  const auto globalDefault = umbriel::resolveWorkspaceLayout(config, identity("DP-2"), "chat", 1);
  CHECK_EQ(*globalDefault.scrolling.defaultExtentFraction, 0.2);
}

UMBRIEL_TEST(outputStripAlignmentInheritsAndAllowsWorkspaceOverrides) {
  using umbriel::UnderfullStripAlign;
  Config config;
  config.layout.scrolling.underfullStripAlign = UnderfullStripAlign::Left;
  OutputRule output;
  output.name = "DP-1";
  output.layout.scrolling.underfullStripAlign = UnderfullStripAlign::Right;
  config.outputs.push_back(std::move(output));
  WorkspaceConfig rule;
  rule.name = "dev";
  rule.layout.scrolling.centerUnderfullStrip = true;
  config.workspaceRules.push_back(std::move(rule));

  const auto alignment = [&](const char* connector, const char* name) {
    return umbriel::resolveWorkspaceLayout(config, identity(connector), name, 0).scrolling.underfullStrip;
  };
  CHECK(alignment("DP-2", "chat") == UnderfullStripAlign::Left);
  CHECK(alignment("DP-1", "chat") == UnderfullStripAlign::Right);
  CHECK(alignment("DP-1", "dev") == UnderfullStripAlign::Center);
  config.workspaceRules.front().layout.scrolling.centerUnderfullStrip = false;
  CHECK(alignment("DP-1", "dev") == UnderfullStripAlign::Start);
  config.workspaceRules.front().layout.scrolling.underfullStripAlign = UnderfullStripAlign::Center;
  CHECK(alignment("DP-1", "dev") == UnderfullStripAlign::Center);
}

UMBRIEL_TEST(outputLayoutModePrecedesWorkspaceRulesAndFollowsGlobalLayout) {
  Config config;
  config.layout.mode = LayoutMode::Scrolling;

  OutputRule output;
  output.name = "DP-1";
  output.layout.mode = LayoutMode::Dwindle;
  config.outputs.push_back(std::move(output));

  WorkspaceConfig globalWorkspace;
  globalWorkspace.name = "dev";
  globalWorkspace.layout.mode = LayoutMode::Master;
  config.workspaceRules.push_back(std::move(globalWorkspace));

  WorkspaceConfig outputWorkspace;
  outputWorkspace.index = 1;
  outputWorkspace.output = "DP-1";
  outputWorkspace.layout.mode = LayoutMode::Stacking;
  config.workspaceRules.push_back(std::move(outputWorkspace));
  CHECK(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0).mode == LayoutMode::Stacking);
  CHECK(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "chat", 1).mode == LayoutMode::Dwindle);
  CHECK(umbriel::resolveWorkspaceLayout(config, identity("DP-2"), "dev", 0).mode == LayoutMode::Master);
  CHECK(umbriel::resolveWorkspaceLayout(config, identity("DP-2"), "chat", 1).mode == LayoutMode::Scrolling);
  CHECK(umbriel::resolveUnnamedWorkspaceLayout(config, identity("DP-1"), 3).mode == LayoutMode::Dwindle);
}

UMBRIEL_TEST(outputSpecificWorkspaceRulesBeatLaterGlobalRules) {
  Config config;

  WorkspaceConfig specific;
  specific.index = 1;
  specific.output = "microstep msi g2712f cd6t084401192";
  specific.layout.gap = 20;
  config.workspaceRules.push_back(std::move(specific));
  WorkspaceConfig global;
  global.name = "dev";
  global.layout.gap = 12;
  config.workspaceRules.push_back(std::move(global));

  constexpr OutputIdentity monitor = identity("HDMI-A-1", "Microstep", "MSI G2712F", "CD6T084401192");
  const auto onMonitor = umbriel::resolveWorkspaceLayout(config, monitor, "dev", 0);
  CHECK_EQ(onMonitor.gap, 20);

  const auto elsewhere = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0);
  CHECK_EQ(elsewhere.gap, 12);
}

UMBRIEL_TEST(omittedScrollingDefaultWidthRemainsUnset) {
  Config config;

  const auto global = umbriel::resolveGlobalLayout(config);
  CHECK(!global.scrolling.defaultExtentFraction.has_value());

  const auto workspace = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0);
  CHECK(!workspace.scrolling.defaultExtentFraction.has_value());
}

UMBRIEL_TEST(workspaceInventoryResolvesStaticAndDynamicOutputs) {
  Config config;
  OutputRule fixed;
  fixed.name = "DP-1";
  fixed.workspaces = std::vector<std::string>{"main", "web"};
  config.outputs.push_back(std::move(fixed));

  WorkspaceConfig web;
  web.name = "web";
  web.homeOutput = "DP-1";
  web.layout.gap = 24;
  config.workspaceRules.push_back(std::move(web));

  OutputRule counted;
  counted.name = "DP-3";
  counted.workspaces = size_t{3};
  config.outputs.push_back(std::move(counted));

  WorkspaceConfig countedIndex;
  countedIndex.index = 2;
  countedIndex.output = "DP-3";
  countedIndex.layout.gap = 31;
  CHECK(umbriel::workspaceRuleTargetExists(config, countedIndex));
  config.workspaceRules.push_back(std::move(countedIndex));

  // Shorthand `workspaces = ["main", "web"]` sets DP-1 to global mode and registers global declarations.
  const auto staticSet = umbriel::resolveWorkspacesForOutput(config, identity("DP-1"));
  CHECK(!staticSet.dynamic);
  CHECK(staticSet.global);
  CHECK(staticSet.workspaces.empty());
  const auto declared = umbriel::resolveDeclaredWorkspaces(config);
  CHECK_EQ(declared.size(), size_t{2});
  CHECK_EQ(declared[0].name, std::string{"main"});
  CHECK_EQ(declared[0].homeOutput, std::string{"DP-1"});
  CHECK_EQ(declared[1].name, std::string{"web"});
  CHECK_EQ(declared[1].homeOutput, std::string{"DP-1"});
  CHECK_EQ(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "web", 1).gap, 24);
  const auto countedSet = umbriel::resolveWorkspacesForOutput(config, identity("DP-3"));
  CHECK(!countedSet.dynamic);
  CHECK_EQ(countedSet.workspaces.size(), size_t{3});
  if (countedSet.workspaces.size() == 3) {
    CHECK_EQ(countedSet.workspaces[0].name, std::string{"1"});
    CHECK(!countedSet.workspaces[0].named);
    CHECK_EQ(countedSet.workspaces[1].name, std::string{"2"});
    CHECK(!countedSet.workspaces[1].named);
    CHECK_EQ(countedSet.workspaces[1].layout.gap, 31);
    CHECK(countedSet.workspaces[1].layout.mode == LayoutMode::Scrolling);
    CHECK_EQ(countedSet.workspaces[2].name, std::string{"3"});
    CHECK(!countedSet.workspaces[2].named);
  }

  const auto dynamicSet = umbriel::resolveWorkspacesForOutput(config, identity("DP-2"));
  CHECK(dynamicSet.dynamic);
  CHECK_EQ(dynamicSet.workspaces.size(), size_t{1});
  CHECK_EQ(dynamicSet.workspaces[0].name, std::string{"1"});
  CHECK(!dynamicSet.workspaces[0].named);

  config.workspaces.emptyAbove = true;
  const auto dynamicSetWithEmptyAbove = umbriel::resolveWorkspacesForOutput(config, identity("DP-2"));
  CHECK(dynamicSetWithEmptyAbove.dynamic);
  CHECK_EQ(dynamicSetWithEmptyAbove.workspaces.size(), size_t{2});
  if (dynamicSetWithEmptyAbove.workspaces.size() == 2) {
    CHECK_EQ(dynamicSetWithEmptyAbove.workspaces[0].name, std::string{"1"});
    CHECK(!dynamicSetWithEmptyAbove.workspaces[0].named);
    CHECK_EQ(dynamicSetWithEmptyAbove.workspaces[1].name, std::string{"2"});
    CHECK(!dynamicSetWithEmptyAbove.workspaces[1].named);
  }
}

UMBRIEL_TEST(declaredNamedWorkspacesResolveGloballyWithHomeOutputs) {
  Config config;

  WorkspaceConfig numericName;
  numericName.name = "1";
  numericName.layout.mode = LayoutMode::Master;
  config.workspaceRules.push_back(std::move(numericName));

  WorkspaceConfig global;
  global.name = "GLOBAL";
  config.workspaceRules.push_back(std::move(global));

  WorkspaceConfig leftOnly;
  leftOnly.name = "LEFT";
  leftOnly.homeOutput = "DP-1";
  leftOnly.layout.mode = LayoutMode::Dwindle;
  config.workspaceRules.push_back(std::move(leftOnly));

  const auto declared = umbriel::resolveDeclaredWorkspaces(config);
  CHECK_EQ(declared.size(), size_t{3});
  if (declared.size() == 3) {
    CHECK_EQ(declared[0].name, std::string{"1"});
    CHECK(declared[0].homeOutput.empty());
    CHECK(declared[0].persistent);
    CHECK_EQ(declared[1].name, std::string{"GLOBAL"});
    CHECK_EQ(declared[2].name, std::string{"LEFT"});
    CHECK_EQ(declared[2].homeOutput, std::string{"DP-1"});
  }

  // Dynamic outputs only create their anonymous sentinel workspaces; declared names attach via Server.
  const auto left = umbriel::resolveWorkspacesForOutput(config, identity("DP-1"));
  CHECK(left.dynamic);
  CHECK_EQ(left.workspaces.size(), size_t{1});
  CHECK(!left.workspaces[0].named);

  const auto unnamedNumericLabel = umbriel::resolveUnnamedWorkspaceLayout(config, identity("DP-1"), 0);
  const auto explicitNumericName = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "1", 0);
  CHECK(unnamedNumericLabel.mode == LayoutMode::Scrolling);
  CHECK(explicitNumericName.mode == LayoutMode::Master);
}

UMBRIEL_TEST(dynamicWorkspaceMinimumIsPerOutput) {
  Config config;
  OutputRule padded;
  padded.name = "DP-1";
  padded.minWorkspaces = 3;
  config.outputs.push_back(std::move(padded));

  CHECK_EQ(umbriel::resolveDynamicWorkspaceMinimum(config, identity("DP-1")), size_t{3});
  CHECK_EQ(umbriel::resolveDynamicWorkspaceMinimum(config, identity("DP-2")), size_t{1});

  const auto paddedSet = umbriel::resolveWorkspacesForOutput(config, identity("DP-1"));
  CHECK(paddedSet.dynamic);
  CHECK_EQ(paddedSet.workspaces.size(), size_t{3});
  if (paddedSet.workspaces.size() == 3) {
    CHECK_EQ(paddedSet.workspaces[0].name, std::string{"1"});
    CHECK_EQ(paddedSet.workspaces[2].name, std::string{"3"});
  }

  const auto bareSet = umbriel::resolveWorkspacesForOutput(config, identity("DP-2"));
  CHECK(bareSet.dynamic);
  CHECK_EQ(bareSet.workspaces.size(), size_t{1});

  // The leading empty is an extra entry only where it exceeds the minimum.
  config.workspaces.emptyAbove = true;
  CHECK_EQ(umbriel::resolveWorkspacesForOutput(config, identity("DP-1")).workspaces.size(), size_t{3});
  CHECK_EQ(umbriel::resolveWorkspacesForOutput(config, identity("DP-2")).workspaces.size(), size_t{2});
}
UMBRIEL_TEST(workspaceRulesMatchConnectorAndDescriptorWithoutOutputSection) {
  Config config;

  WorkspaceConfig connector;
  connector.index = 1;
  connector.output = "hdmi-a-1";
  connector.layout.gap = 18;
  config.workspaceRules.push_back(std::move(connector));

  WorkspaceConfig descriptor;
  descriptor.index = 1;
  descriptor.output = "microstep msi g2712f cd6t084401192";
  descriptor.layout.mode = LayoutMode::Dwindle;
  config.workspaceRules.push_back(std::move(descriptor));

  constexpr OutputIdentity monitor = identity("HDMI-A-1", "Microstep", "MSI G2712F", "CD6T084401192");
  const auto resolved = umbriel::resolveWorkspaceLayout(config, monitor, "1", 0);
  CHECK_EQ(resolved.gap, 18);
  CHECK(resolved.mode == LayoutMode::Dwindle);
}

UMBRIEL_TEST(descriptorOutputRuleOverridesConnectorFallback) {
  Config config;
  config.layout.scrolling.defaultExtentFraction = 0.5;

  OutputRule connector;
  connector.name = "HDMI-A-1";
  connector.workspaces = std::vector<std::string>{"fallback"};
  connector.layout.scrolling.defaultExtentFraction = 0.25;
  config.outputs.push_back(std::move(connector));

  OutputRule descriptor;
  descriptor.name = "Microstep MSI G2712F CD6T084401192";
  descriptor.workspaces = std::vector<std::string>{"specific"};
  descriptor.layout.scrolling.defaultExtentFraction = 0.75;
  config.outputs.push_back(std::move(descriptor));

  constexpr OutputIdentity monitor = identity("HDMI-A-1", "Microstep", "MSI G2712F", "CD6T084401192");
  const OutputRule* selected = umbriel::findOutputRule(config, monitor);
  CHECK(selected != nullptr);
  if (selected != nullptr) {
    CHECK_EQ(selected->name, std::string{"Microstep MSI G2712F CD6T084401192"});
    CHECK_EQ(*selected->layout.scrolling.defaultExtentFraction, 0.75);
  }

  const auto resolved = umbriel::resolveWorkspacesForOutput(config, monitor);
  CHECK(!resolved.dynamic);
  CHECK(resolved.global);
  CHECK(resolved.workspaces.empty());
  const auto declared = umbriel::resolveDeclaredWorkspaces(config);
  CHECK_EQ(declared.size(), size_t{2});
  CHECK_EQ(declared[1].name, std::string{"specific"});
  CHECK_EQ(umbriel::resolveWorkspaceLayout(config, monitor, "specific", 0).scrolling.defaultExtentFraction, 0.75);
}

// Scrolling runs perpendicular to the workspace axis, and a descriptor rule that
// omits the axis does not inherit the connector rule's.
UMBRIEL_TEST(workspaceAxisSelectsTheStripDirectionPerOutput) {
  Config config;

  OutputRule connector;
  connector.name = "HDMI-A-1";
  connector.workspaceAxis = umbriel::WorkspaceAxis::Horizontal;
  config.outputs.push_back(std::move(connector));

  OutputRule descriptor;
  descriptor.name = "Microstep MSI G2712F CD6T084401192";
  config.outputs.push_back(std::move(descriptor));

  OutputRule horizontal;
  horizontal.name = "DP-1";
  horizontal.workspaceAxis = umbriel::WorkspaceAxis::Horizontal;
  config.outputs.push_back(std::move(horizontal));

  constexpr OutputIdentity monitor = identity("HDMI-A-1", "Microstep", "MSI G2712F", "CD6T084401192");
  CHECK(umbriel::resolveWorkspaceAxis(config, monitor) == umbriel::WorkspaceAxis::Vertical);
  CHECK(
      umbriel::resolveWorkspaceLayout(config, monitor, "1", 0).scrolling.direction
      == umbriel::ScrollingDirection::Horizontal
  );

  CHECK(umbriel::resolveWorkspaceAxis(config, identity("DP-1")) == umbriel::WorkspaceAxis::Horizontal);
  CHECK(
      umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "1", 0).scrolling.direction
      == umbriel::ScrollingDirection::Vertical
  );

  CHECK(umbriel::resolveWorkspaceAxis(config, identity("DP-9")) == umbriel::WorkspaceAxis::Vertical);
  CHECK(
      umbriel::resolveWorkspaceLayout(config, identity("DP-9"), "1", 0).scrolling.direction
      == umbriel::ScrollingDirection::Horizontal
  );
}

// A workspace rule cannot override the resolved strip direction.
UMBRIEL_TEST(workspaceRulesCannotOverrideTheResolvedStripDirection) {
  Config config;

  OutputRule horizontal;
  horizontal.name = "DP-1";
  horizontal.workspaceAxis = umbriel::WorkspaceAxis::Horizontal;
  config.outputs.push_back(std::move(horizontal));

  WorkspaceConfig rule;
  rule.name = "dev";
  rule.layout.scrolling.centerFocused = umbriel::CenterFocusedColumn::Always;
  config.workspaceRules.push_back(std::move(rule));

  const auto resolved = umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0);
  CHECK(resolved.scrolling.centerFocused == umbriel::CenterFocusedColumn::Always);
  CHECK(resolved.scrolling.direction == umbriel::ScrollingDirection::Vertical);
}

// The overview reads it from the picked window's workspace, so one workspace can opt out of a global default.
UMBRIEL_TEST(workspaceRuleOverridesCenterOnOverviewSelect) {
  Config config;
  config.layout.scrolling.centerOnOverviewSelect = true;

  WorkspaceConfig rule;
  rule.name = "dev";
  rule.layout.scrolling.centerOnOverviewSelect = false;
  config.workspaceRules.push_back(std::move(rule));

  CHECK(!umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "dev", 0).scrolling.centerOnOverviewSelect);
  CHECK(umbriel::resolveWorkspaceLayout(config, identity("DP-1"), "other", 1).scrolling.centerOnOverviewSelect);
}

UMBRIEL_TEST(fixedWorkspaceTargetSelectsItsUniqueOutput) {
  Config config;

  OutputRule primary;
  primary.name = "DP-1";
  primary.workspaces = std::vector<std::string>{"1", "2", "3", "COMMON"};
  config.outputs.push_back(std::move(primary));

  OutputRule chat;
  chat.name = "HDMI-A-1";
  chat.workspaces = std::vector<std::string>{"CHAT", "COMMON"};
  config.outputs.push_back(std::move(chat));

  OutputRule dynamic;
  dynamic.name = "DP-2";
  config.outputs.push_back(std::move(dynamic));

  CHECK_EQ(umbriel::uniqueFixedWorkspaceOwner(config, 3), config.outputs.data());
  CHECK(umbriel::uniqueFixedWorkspaceOwner(config, 0) == nullptr);
  CHECK(umbriel::uniqueFixedWorkspaceOwner(config, 4) == nullptr);
  CHECK_EQ(umbriel::uniqueFixedWorkspaceOwner(config, "1"), config.outputs.data());
  CHECK_EQ(umbriel::uniqueFixedWorkspaceOwner(config, "CHAT"), config.outputs.data() + 1);
  CHECK(umbriel::uniqueFixedWorkspaceOwner(config, "COMMON") == nullptr);
  CHECK(umbriel::uniqueFixedWorkspaceOwner(config, "missing") == nullptr);
}

UMBRIEL_TEST(windowRulesMergeMatchingFieldsInOrder) {
  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.opacity = 0.5;
  app.blur = true;
  app.defaultFocused = false;
  app.defaultPinned = true;
  app.defaultScrollingColumn = "browser-stack";
  app.defaultScrollingColumnOrder = 20;
  app.focusOnActivate = false;
  app.vrr = VrrMode::Disabled;
  app.allowTearing = false;
  app.allowShortcutsInhibit = false;
  app.hdr = umbriel::HdrMode::Off;
  app.defaultPosition = umbriel::WindowPosition{
      .x = 12,
      .y = 24,
      .anchor = umbriel::WindowPositionAnchor::TopRight,
  };
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("shell");
  title.opacity = 0.8;
  title.focusOnActivate = true;
  title.vrr = VrrMode::Always;
  title.allowTearing = true;
  title.allowShortcutsInhibit = true;
  title.hdr = umbriel::HdrMode::On;
  title.defaultPinned = false;
  title.defaultScrollingColumn = "terminals";
  title.defaultScrollingColumnOrder = 10;
  config.windowRules.push_back(std::move(title));

  WindowRule unfocused;
  unfocused.matchFocused = false;
  unfocused.defaultFloating = true;
  config.windowRules.push_back(std::move(unfocused));

  const auto resolved =
      umbriel::resolveWindowRules(config, "foot", "project shell", std::nullopt, ContentType::None, {}, 0);
  CHECK(resolved.opacity && *resolved.opacity == 0.8);
  CHECK(resolved.blur && *resolved.blur);
  CHECK(resolved.defaultFloating && *resolved.defaultFloating);
  CHECK(resolved.defaultPosition.has_value());
  CHECK_EQ(resolved.defaultPosition->x, 12);
  CHECK_EQ(resolved.defaultPosition->y, 24);
  CHECK(resolved.defaultPosition->anchor == umbriel::WindowPositionAnchor::TopRight);
  CHECK(resolved.defaultFocused && !*resolved.defaultFocused);
  CHECK(resolved.defaultPinned && !*resolved.defaultPinned);
  CHECK(resolved.defaultScrollingColumn && *resolved.defaultScrollingColumn == "terminals");
  CHECK(resolved.defaultScrollingColumnOrder && *resolved.defaultScrollingColumnOrder == 10);
  CHECK(resolved.focusOnActivate && *resolved.focusOnActivate);
  CHECK(resolved.vrr == VrrMode::Always);
  CHECK(resolved.allowTearing && *resolved.allowTearing);
  CHECK(resolved.allowShortcutsInhibit && *resolved.allowShortcutsInhibit);
  CHECK(resolved.hdr == umbriel::HdrMode::On);

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "editor", std::nullopt, ContentType::None, {}, 0);
  CHECK(appOnly.defaultPinned && *appOnly.defaultPinned);
  CHECK(appOnly.defaultScrollingColumn && *appOnly.defaultScrollingColumn == "browser-stack");
  CHECK(appOnly.defaultScrollingColumnOrder && *appOnly.defaultScrollingColumnOrder == 20);
  CHECK(appOnly.vrr == VrrMode::Disabled);
  CHECK(appOnly.allowTearing && !*appOnly.allowTearing);
  CHECK(appOnly.allowShortcutsInhibit && !*appOnly.allowShortcutsInhibit);
  CHECK(appOnly.hdr == umbriel::HdrMode::Off);

  const auto focused = umbriel::resolveWindowRules(
      config, "foot", "project shell", std::nullopt, ContentType::None, {.focused = true}, 0
  );
  CHECK(focused.opacity && *focused.opacity == 0.8);
  CHECK(!focused.defaultFloating);
  CHECK(umbriel::anyWindowRuleHasTitlePattern(config));
}

// Decoration overrides merge per field like every other dynamic effect: the last
// matching rule that names a key wins it, and a key no rule sets stays unset so
// the window keeps the global [appearance] value.
UMBRIEL_TEST(windowRuleDecorationOverridesMergePerField) {

  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.borderWidth = 0;
  app.shadow = false;
  app.outerBorderWidth = 3;
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("editor");
  title.cornerRadius = 0;
  title.shadow = true;
  config.windowRules.push_back(std::move(title));

  const auto both = umbriel::resolveWindowRules(config, "foot", "editor", std::nullopt, ContentType::None, {}, 0);
  CHECK(both.borderWidth && *both.borderWidth == 0);
  CHECK(both.outerBorderWidth && *both.outerBorderWidth == 3);
  CHECK(both.cornerRadius && *both.cornerRadius == 0);
  CHECK(both.shadow && *both.shadow);

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "docs", std::nullopt, ContentType::None, {}, 0);
  CHECK(appOnly.borderWidth && *appOnly.borderWidth == 0);
  CHECK(appOnly.shadow && !*appOnly.shadow);
  CHECK(!appOnly.cornerRadius);
}

// A rule's animation overrides resolve per field for the windows it matches, and nothing else: the last matching rule
// wins a field, a field no rule sets stays unset so the window keeps the global [animation] value, an explicit false
// survives, and an unmatched window resolves nothing.
UMBRIEL_TEST(windowRuleAnimationOverridesMergePerField) {
  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.animationWindowsInStyle = umbriel::WindowAnimationStyle::Slide;
  app.animationWindowsInDurationMs = 1200;
  app.animationWindowsOutEnabled = false;
  app.animationWindowsMoveCurve = umbriel::AnimationCurve{.easing = umbriel::Easing::Linear};
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("editor");
  title.animationWindowsInStyle = umbriel::WindowAnimationStyle::Fade;
  title.animationWindowsInScale = 0.3;
  config.windowRules.push_back(std::move(title));

  const auto both = umbriel::resolveWindowRules(config, "foot", "editor", std::nullopt, ContentType::None, {}, 0);
  CHECK(both.animationWindowsInStyle && *both.animationWindowsInStyle == umbriel::WindowAnimationStyle::Fade);
  CHECK(both.animationWindowsInDurationMs && *both.animationWindowsInDurationMs == 1200);
  CHECK(both.animationWindowsInScale && *both.animationWindowsInScale == 0.3);
  CHECK(both.animationWindowsOutEnabled && !*both.animationWindowsOutEnabled);
  CHECK(both.animationWindowsMoveCurve && both.animationWindowsMoveCurve->easing == umbriel::Easing::Linear);

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "docs", std::nullopt, ContentType::None, {}, 0);
  CHECK(appOnly.animationWindowsInStyle && *appOnly.animationWindowsInStyle == umbriel::WindowAnimationStyle::Slide);
  CHECK(!appOnly.animationWindowsInScale);

  const auto unmatched =
      umbriel::resolveWindowRules(config, "other", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!unmatched.animationWindowsInStyle.has_value());
  CHECK(!unmatched.animationWindowsOutEnabled.has_value());
}

// Effect names merge by the same last-writer-wins rule, and an explicit "" clears an inherited override.
UMBRIEL_TEST(windowRuleAnimationEffectOverridesUseLastWriterWins) {
  Config config;
  WindowRule first;
  first.appIdPatterns.add("foot");
  first.animationWindowsInEffect = "wipe";
  first.animationWindowsOutEffect = "fade";
  WindowRule second = first;
  second.animationWindowsInEffect = "spin";
  second.animationWindowsOutEffect.reset();
  config.windowRules = {first, second};

  const auto resolved =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(resolved.animationWindowsInEffect == "spin");
  CHECK(resolved.animationWindowsOutEffect == "fade");

  config.windowRules[1].animationWindowsOutEffect = "";
  const auto cleared =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(cleared.animationWindowsOutEffect == "");
}

UMBRIEL_TEST(windowRuleEffectOverridesUseLastWriterWins) {
  umbriel::Config config;
  umbriel::WindowRule first;
  first.appIdPatterns.add("foot");
  first.borderEffect = "pulse";
  first.borderUnfocused = true;
  first.windowEffect = "lines";
  first.backdropEffect = "glass";
  umbriel::WindowRule second = first;
  second.borderEffect = "off";
  second.borderUnfocused = false;
  second.windowEffect.reset();
  second.backdropEffect = "off";
  config.windowRules = {first, second};
  const auto resolved =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(resolved.borderEffect == "off");
  CHECK(resolved.borderUnfocused == false);
  CHECK(resolved.windowEffect == "lines");
  CHECK(resolved.backdropEffect == "off");

  config.windowRules[1].borderUnfocused.reset();
  config.windowRules[1].backdropEffect.reset();
  const auto inherited =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(inherited.borderUnfocused == true);
  CHECK(inherited.backdropEffect == "glass");
  const auto unmatched =
      umbriel::resolveWindowRules(config, "other", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!unmatched.borderUnfocused.has_value());
  CHECK(!unmatched.backdropEffect.has_value());
}

UMBRIEL_TEST(windowRulesMergeWorkspaceTargetsAcrossSelectorKinds) {
  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.defaultWorkspace = umbriel::WorkspaceReference{umbriel::WorkspaceIndex{2}};
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("chat");
  title.defaultWorkspace = umbriel::WorkspaceReference{umbriel::WorkspaceName{"2"}};
  config.windowRules.push_back(std::move(title));

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "editor", std::nullopt, ContentType::None, {}, 0);
  const auto* position =
      appOnly.defaultWorkspace ? std::get_if<umbriel::WorkspaceIndex>(&*appOnly.defaultWorkspace) : nullptr;
  CHECK(position != nullptr);
  CHECK(position != nullptr && position->value == 2);

  const auto merged =
      umbriel::resolveWindowRules(config, "foot", "project chat", std::nullopt, ContentType::None, {}, 0);
  const auto* name = merged.defaultWorkspace ? std::get_if<umbriel::WorkspaceName>(&*merged.defaultWorkspace) : nullptr;
  CHECK(name != nullptr);
  CHECK(name != nullptr && name->value == "2");
}

UMBRIEL_TEST(windowRulesMatchExactWorkspaceNamesAndOutputScopedPositions) {
  Config config;
  WindowRule named;
  named.matchWorkspace = umbriel::WorkspaceName{"2"};
  named.blockCapture = true;
  named.opacity = 0.5;
  config.windowRules.push_back(named);
  const auto left = identity("DP-1");
  const auto right = identity("DP-2");
  const auto resolve = [&](const umbriel::WindowRuleState& state, const OutputIdentity* output = nullptr) {
    return umbriel::resolveWindowRules(config, "app", "title", std::nullopt, ContentType::None, state, 0, output);
  };
  CHECK(!resolve({}).blockCapture);
  CHECK(!resolve({.workspaceIndex = 2}).blockCapture);
  CHECK(resolve({.workspaceName = "2", .workspaceIndex = 1}).blockCapture.value_or(false));
  CHECK_EQ(resolve({.workspaceName = "2"}).opacity.value_or(1.0), 0.5);
  CHECK(!resolve({.workspaceName = "private"}).blockCapture);
  config.windowRules.front().matchWorkspace = umbriel::WorkspaceName{"private"};
  CHECK(!resolve({.workspaceName = "Private"}).blockCapture);
  CHECK(!resolve({.workspaceName = "private-extra"}).blockCapture);
  CHECK(resolve({.workspaceName = "private"}).blockCapture.value_or(false));

  WindowRule positional;
  positional.matchWorkspace = umbriel::WorkspaceIndex{2};
  positional.outputPatterns.add("^DP-1$");
  positional.appIdPatterns.add("^app$");
  positional.blockCapture = true;
  config.windowRules = {positional};
  CHECK(resolve({.workspaceIndex = 2}, &left).blockCapture.value_or(false));
  CHECK(!resolve({.workspaceIndex = 1}, &left).blockCapture);
  CHECK(!resolve({.workspaceIndex = 2}, &right).blockCapture);
  CHECK(!resolve({.workspaceIndex = 2}).blockCapture);
  CHECK(!umbriel::resolveWindowRules(
             config, "other", "title", std::nullopt, ContentType::None, {.workspaceIndex = 2}, 0, &left
  )
             .blockCapture);
  config.windowRules.front().blockCapture = false;
  CHECK(!resolve({.workspaceIndex = 2}, &left).blockCapture.value_or(true));
}

UMBRIEL_TEST(windowRuleOutputMatchesConnectorOrDescriptor) {
  Config config;

  WindowRule connector;
  connector.appIdPatterns.add("^obsidian$");
  connector.outputPatterns.add("^HDMI-A-1$");
  connector.defaultScrollingExtent = 1.0;
  config.windowRules.push_back(std::move(connector));

  WindowRule descriptor;
  descriptor.outputPatterns.add("AU Optronics");
  descriptor.defaultScrollingExtent = 0.5;
  config.windowRules.push_back(std::move(descriptor));

  const OutputIdentity hdmi = identity("HDMI-A-1", "Dell", "U2723QE", "CN-0");
  const OutputIdentity edidless = identity("DP-2");
  const OutputIdentity otherPanel = identity("DP-3", "AU Optronics", "0x6693", "Unknown");

  // The connector rule is the only one matching the HDMI output's identity.
  const auto onHdmi =
      umbriel::resolveWindowRules(config, "obsidian", std::nullopt, std::nullopt, ContentType::None, {}, 0, &hdmi);
  CHECK(onHdmi.defaultScrollingExtent && *onHdmi.defaultScrollingExtent == 1.0);

  // The descriptor form matches make/model/serial as `umbriel outputs` prints it.
  const auto onDp3 = umbriel::resolveWindowRules(
      config, "obsidian", std::nullopt, std::nullopt, ContentType::None, {}, 0, &otherPanel
  );
  CHECK(onDp3.defaultScrollingExtent && *onDp3.defaultScrollingExtent == 0.5);

  // An EDID-less output only answers to its connector, never "Unknown Unknown Unknown".
  const auto unknown =
      umbriel::resolveWindowRules(config, "obsidian", std::nullopt, std::nullopt, ContentType::None, {}, 0, &edidless);
  CHECK(!unknown.defaultScrollingExtent);

  // No output context matches no output selector.
  const auto noOutput =
      umbriel::resolveWindowRules(config, "obsidian", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!noOutput.defaultScrollingExtent);
}

UMBRIEL_TEST(windowRulesMergeClientBlurRequestsLastWriterWins) {
  Config config;
  const auto resolve = [&](std::string_view appId, std::string_view title) {
    return umbriel::resolveWindowRules(config, appId, title, std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve("app", "window").blurClientRequests.has_value());

  WindowRule defaults;
  defaults.blurClientRequests = false;
  config.windowRules.push_back(defaults);
  WindowRule allowed;
  allowed.appIdPatterns.add("^app$");
  allowed.blurClientRequests = true;
  config.windowRules.push_back(allowed);
  WindowRule denied;
  denied.titlePatterns.add("^private$");
  denied.blurClientRequests = false;
  config.windowRules.push_back(denied);

  CHECK(resolve("app", "window").blurClientRequests == true);
  CHECK(resolve("app", "private").blurClientRequests == false);
  CHECK(resolve("other", "window").blurClientRequests == false);
}

UMBRIEL_TEST(windowRulesMergeDefaultScratchpadLastWriterWins) {
  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.inheritScratchpad = true;
  app.defaultScratchpad = "terminal";
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("music");
  title.inheritScratchpad = false;
  title.defaultScratchpad = "media";
  config.windowRules.push_back(std::move(title));

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {}, 0);
  CHECK(appOnly.inheritScratchpad == true);
  CHECK(appOnly.defaultScratchpad == "terminal");

  const auto merged = umbriel::resolveWindowRules(config, "foot", "music", std::nullopt, ContentType::None, {}, 0);
  CHECK(merged.inheritScratchpad == false);
  CHECK(merged.defaultScratchpad == "media");
}

UMBRIEL_TEST(windowRulesMergeSizingFieldsLastWriterWins) {
  Config config;

  WindowRule first;
  first.appIdPatterns.add("^utility$");
  first.defaultFloating = true;
  first.defaultFloatingWidthPx = 800;
  first.defaultFloatingWidth = 0.5;
  first.defaultFloatingHeight = 0.5;
  first.defaultScrollingExtent = 0.5;
  first.defaultScrollingExtentPx = 800;
  config.windowRules.push_back(std::move(first));

  const auto sameRule =
      umbriel::resolveWindowRules(config, "utility", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(sameRule.defaultFloatingWidthPx && *sameRule.defaultFloatingWidthPx == 800);
  CHECK(sameRule.defaultFloatingWidth && *sameRule.defaultFloatingWidth == 0.5);
  CHECK(sameRule.defaultScrollingExtentPx && *sameRule.defaultScrollingExtentPx == 800);
  CHECK(sameRule.defaultScrollingExtent && *sameRule.defaultScrollingExtent == 0.5);

  WindowRule second;
  second.appIdPatterns.add("^utility$");
  second.defaultScrollingExtent = 0.75;
  second.defaultFloatingWidth = 0.6;
  second.defaultFloatingHeight = 0.75;
  config.windowRules.push_back(std::move(second));

  const auto resolved =
      umbriel::resolveWindowRules(config, "utility", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(resolved.defaultFloating && *resolved.defaultFloating);
  CHECK(!resolved.defaultFloatingWidthPx);
  CHECK(resolved.defaultFloatingWidth && *resolved.defaultFloatingWidth == 0.6);
  CHECK(resolved.defaultFloatingHeight && *resolved.defaultFloatingHeight == 0.75);
  // A later rule selecting another unit replaces the earlier unit for that axis or extent.
  CHECK(resolved.defaultScrollingExtent && *resolved.defaultScrollingExtent == 0.75);
  CHECK(!resolved.defaultScrollingExtentPx);
}

UMBRIEL_TEST(windowRulesMergeBorderColorsLastWriterWins) {
  Config config;

  WindowRule app;
  app.appIdPatterns.add("^foot$");
  app.borderColorFocused = std::array<float, 4>{1.0F, 0.0F, 0.0F, 1.0F};
  config.windowRules.push_back(std::move(app));

  WindowRule title;
  title.titlePatterns.add("shell");
  title.borderColorFocused = std::array<float, 4>{0.0F, 1.0F, 0.0F, 1.0F};
  title.borderColorOuter = std::array<float, 4>{0.1F, 0.2F, 0.3F, 1.0F};
  config.windowRules.push_back(std::move(title));

  const auto appOnly = umbriel::resolveWindowRules(config, "foot", "editor", std::nullopt, ContentType::None, {}, 0);
  CHECK(appOnly.borderColorFocused && (*appOnly.borderColorFocused)[0] == 1.0F);
  CHECK(!appOnly.borderColorUnfocused);
  CHECK(!appOnly.borderColorOuter);

  // Each key is independent: the later rule replaces only the keys it sets.
  const auto merged =
      umbriel::resolveWindowRules(config, "foot", "project shell", std::nullopt, ContentType::None, {}, 0);
  CHECK(merged.borderColorFocused && (*merged.borderColorFocused)[1] == 1.0F);
  CHECK(!merged.borderColorUnfocused);
  CHECK(merged.borderColorOuter && (*merged.borderColorOuter)[2] == 0.3F);
}

UMBRIEL_TEST(windowRulesMergeAndClampAppearanceOverrides) {
  Config config;
  WindowRule first;
  first.appIdPatterns.add("^foot$");
  first.titleBarHeight = 20;
  first.titleBarButtonSize = 50;         // exceeds height 20 -> clamped to 20
  first.titleBarButtonGlyphSize = 0;     // clamped to 1
  first.titleBarButtonGlyphStroke = 0.1; // clamped to 0.5
  config.windowRules.push_back(std::move(first));

  const auto resolved = umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {}, 0);
  const auto style = umbriel::resolveTitleBarStyle(config.appearance.titleBar, resolved);
  CHECK_EQ(style.height, 20);
  CHECK_EQ(style.buttonSize, 20);
  CHECK_EQ(style.buttonGlyphSize, 1);
  CHECK_EQ(style.buttonGlyphStroke, 0.5);
}

UMBRIEL_TEST(windowRulesMergeTitleBarColors) {
  Config config;
  WindowRule first;
  first.appIdPatterns.add("^foot$");
  first.titleBarBackground = std::array<float, 4>{0.2F, 0.3F, 0.4F, 1.0F};
  first.titleBarClose = std::array<float, 4>{0.9F, 0.1F, 0.1F, 1.0F};
  config.windowRules.push_back(std::move(first));

  WindowRule second;
  second.titlePatterns.add("override");
  second.titleBarText = std::array<float, 4>{0.8F, 0.8F, 0.8F, 1.0F};
  config.windowRules.push_back(std::move(second));

  const auto merged = umbriel::resolveWindowRules(config, "foot", "override", std::nullopt, ContentType::None, {}, 0);
  const auto colors = umbriel::resolveTitleBarColors(config.colors.titleBar, merged);
  CHECK(colors.background == (std::array<float, 4>{0.2F, 0.3F, 0.4F, 1.0F}));
  CHECK(colors.close == (std::array<float, 4>{0.9F, 0.1F, 0.1F, 1.0F}));
  CHECK(colors.text == (std::array<float, 4>{0.8F, 0.8F, 0.8F, 1.0F}));
  CHECK(colors.backgroundUnfocused == config.colors.titleBar.backgroundUnfocused);
}

UMBRIEL_TEST(windowRulesMatchContentTypesAndComposeSelectors) {
  Config config;

  WindowRule photo;
  photo.matchContentType = ContentType::Photo;
  photo.opacity = 0.25;
  config.windowRules.push_back(std::move(photo));

  WindowRule game;
  game.appIdPatterns.add("^runner$");
  game.titlePatterns.add("playing");
  game.matchContentType = ContentType::Game;
  game.matchFocused = false;
  game.matchAtStartup = true;
  game.opacity = 0.75;
  config.windowRules.push_back(std::move(game));

  WindowRule afterStartup;
  afterStartup.matchContentType = ContentType::Game;
  afterStartup.matchAtStartup = false;
  afterStartup.defaultFloating = true;
  config.windowRules.push_back(std::move(afterStartup));

  WindowRule none;
  none.matchContentType = ContentType::None;
  none.defaultFloating = true;
  config.windowRules.push_back(std::move(none));

  const auto matchingGame =
      umbriel::resolveWindowRules(config, "runner", "now playing", std::nullopt, ContentType::Game, {}, 0);
  CHECK(matchingGame.opacity && *matchingGame.opacity == 0.75);
  CHECK(!matchingGame.defaultFloating);

  const auto wrongApp =
      umbriel::resolveWindowRules(config, "launcher", "now playing", std::nullopt, ContentType::Game, {}, 0);
  CHECK(!wrongApp.opacity);
  const auto wrongTitle =
      umbriel::resolveWindowRules(config, "runner", "paused", std::nullopt, ContentType::Game, {}, 0);
  CHECK(!wrongTitle.opacity);
  const auto wrongFocus = umbriel::resolveWindowRules(
      config, "runner", "now playing", std::nullopt, ContentType::Game, {.focused = true}, 0
  );
  CHECK(!wrongFocus.opacity);
  const auto afterStartupRule = umbriel::resolveWindowRules(
      config, "runner", "now playing", std::nullopt, ContentType::Game, {}, umbriel::kStartupRuleDurationMs
  );
  CHECK(!afterStartupRule.opacity);
  CHECK(afterStartupRule.defaultFloating && *afterStartupRule.defaultFloating);

  const auto matchingPhoto =
      umbriel::resolveWindowRules(config, "viewer", "photo", std::nullopt, ContentType::Photo, {}, 0);
  CHECK(matchingPhoto.opacity && *matchingPhoto.opacity == 0.25);

  const auto matchingNone =
      umbriel::resolveWindowRules(config, "terminal", "shell", std::nullopt, ContentType::None, {}, 0);
  CHECK(matchingNone.defaultFloating && *matchingNone.defaultFloating);

  const auto video = umbriel::resolveWindowRules(config, "viewer", "video", std::nullopt, ContentType::Video, {}, 0);
  CHECK(!video.opacity);
  CHECK(!video.defaultFloating);
}

UMBRIEL_TEST(windowRulesMatchWindowStateSelectors) {
  Config config;

  WindowRule floatingRule;
  floatingRule.matchFloating = true;
  floatingRule.matchScratchpad = false;
  floatingRule.opacity = 0.4;
  config.windowRules.push_back(std::move(floatingRule));

  WindowRule pinnedRule;
  pinnedRule.matchPinned = true;
  pinnedRule.blur = false;
  config.windowRules.push_back(std::move(pinnedRule));

  WindowRule scratchpadRule;
  scratchpadRule.matchScratchpad = true;
  scratchpadRule.opacity = 0.9;
  config.windowRules.push_back(std::move(scratchpadRule));

  WindowRule fullscreenRule;
  fullscreenRule.matchFullscreen = true;
  fullscreenRule.allowTearing = true;
  config.windowRules.push_back(std::move(fullscreenRule));

  WindowRule maximizedRule;
  maximizedRule.matchMaximized = true;
  maximizedRule.borderWidth = 0;
  config.windowRules.push_back(std::move(maximizedRule));

  const auto tiled = umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {}, 0);
  CHECK(!tiled.opacity);
  CHECK(!tiled.blur);
  CHECK(!tiled.borderWidth);
  CHECK(!tiled.allowTearing);

  const auto fullscreen =
      umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {.fullscreen = true}, 0);
  CHECK(fullscreen.allowTearing && *fullscreen.allowTearing);

  const auto maximized =
      umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {.maximized = true}, 0);
  CHECK(maximized.borderWidth && *maximized.borderWidth == 0);

  const auto floating =
      umbriel::resolveWindowRules(config, "foot", "shell", std::nullopt, ContentType::None, {.floating = true}, 0);
  CHECK(floating.opacity && *floating.opacity == 0.4);
  CHECK(!floating.blur);

  // A pinned window is floating too, so both selectors hold at once.
  const auto pinned = umbriel::resolveWindowRules(
      config, "foot", "shell", std::nullopt, ContentType::None, {.floating = true, .pinned = true}, 0
  );
  CHECK(pinned.opacity && *pinned.opacity == 0.4);
  CHECK(pinned.blur && !*pinned.blur);

  // is_scratchpad = false excludes the floating rule; the scratchpad rule wins the opacity.
  const auto scratchpad = umbriel::resolveWindowRules(
      config, "foot", "shell", std::nullopt, ContentType::None, {.floating = true, .scratchpad = true}, 0
  );
  CHECK(scratchpad.opacity && *scratchpad.opacity == 0.9);
}

UMBRIEL_TEST(windowRulesMatchXdgTagsAndComposeSelectors) {
  Config config;

  WindowRule anyGameTag;
  anyGameTag.xdgTagPatterns.add("^game-");
  anyGameTag.opacity = 0.25;
  config.windowRules.push_back(std::move(anyGameTag));

  WindowRule launcher;
  launcher.xdgTagPatterns.add("^game-launcher$");
  launcher.opacity = 0.9;
  launcher.defaultFloating = true;
  config.windowRules.push_back(std::move(launcher));

  WindowRule running;
  running.appIdPatterns.add("^runner$");
  running.titlePatterns.add("playing");
  running.xdgTagPatterns.add("^game-(running|settings)$");
  running.matchContentType = ContentType::Game;
  running.matchFocused = false;
  running.opacity = 0.5;
  config.windowRules.push_back(std::move(running));

  const auto matchingLauncher =
      umbriel::resolveWindowRules(config, "runner", "now playing", "game-launcher", ContentType::Game, {}, 0);
  CHECK(matchingLauncher.opacity && *matchingLauncher.opacity == 0.9);
  CHECK(matchingLauncher.defaultFloating && *matchingLauncher.defaultFloating);

  const auto matchingRunning =
      umbriel::resolveWindowRules(config, "runner", "now playing", "game-running", ContentType::Game, {}, 0);
  CHECK(matchingRunning.opacity && *matchingRunning.opacity == 0.5);

  const auto matchingSecondTag =
      umbriel::resolveWindowRules(config, "runner", "now playing", "game-settings", ContentType::Game, {}, 0);
  CHECK(matchingSecondTag.opacity && *matchingSecondTag.opacity == 0.5);

  const auto wrongApp =
      umbriel::resolveWindowRules(config, "launcher", "now playing", "game-running", ContentType::Game, {}, 0);
  CHECK(wrongApp.opacity && *wrongApp.opacity == 0.25);
  const auto wrongTitle =
      umbriel::resolveWindowRules(config, "runner", "paused", "game-running", ContentType::Game, {}, 0);
  CHECK(wrongTitle.opacity && *wrongTitle.opacity == 0.25);
  const auto wrongContent =
      umbriel::resolveWindowRules(config, "runner", "now playing", "game-running", ContentType::Video, {}, 0);
  CHECK(wrongContent.opacity && *wrongContent.opacity == 0.25);
  const auto wrongFocus = umbriel::resolveWindowRules(
      config, "runner", "now playing", "game-running", ContentType::Game, {.focused = true}, 0
  );
  CHECK(wrongFocus.opacity && *wrongFocus.opacity == 0.25);

  const auto missingTag =
      umbriel::resolveWindowRules(config, "runner", "now playing", std::nullopt, ContentType::Game, {}, 0);
  CHECK(!missingTag.opacity);
  CHECK(!missingTag.defaultFloating);
  const auto unknownTag =
      umbriel::resolveWindowRules(config, "runner", "now playing", "browser", ContentType::Game, {}, 0);
  CHECK(!unknownTag.opacity);
  CHECK(!unknownTag.defaultFloating);
}

UMBRIEL_TEST(windowRulesAcceptSeveralPatternsPerSelector) {
  Config config;

  // One rule per selector, so a case supplies a matching value only for the selector it exercises.
  WindowRule byAppId;
  byAppId.appIdPatterns.add("^mpv$");
  byAppId.appIdPatterns.add("^celluloid$");
  byAppId.opacity = 0.5;
  config.windowRules.push_back(std::move(byAppId));

  WindowRule byTitle;
  byTitle.titlePatterns.add("^Big [Pp]icture$");
  byTitle.titlePatterns.add("^Small [Pp]icture$");
  byTitle.defaultFloating = true;
  config.windowRules.push_back(std::move(byTitle));

  WindowRule byTag;
  byTag.xdgTagPatterns.add("^media-");
  byTag.xdgTagPatterns.add("^picture$");
  byTag.defaultMaximize = true;
  config.windowRules.push_back(std::move(byTag));

  const auto firstApp =
      umbriel::resolveWindowRules(config, "mpv", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(firstApp.opacity && *firstApp.opacity == 0.5);
  const auto secondApp =
      umbriel::resolveWindowRules(config, "celluloid", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(secondApp.opacity && *secondApp.opacity == 0.5);
  const auto neitherApp =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!neitherApp.opacity);

  const auto firstTitle =
      umbriel::resolveWindowRules(config, "foot", "Big Picture", std::nullopt, ContentType::None, {}, 0);
  CHECK(firstTitle.defaultFloating && *firstTitle.defaultFloating);
  const auto secondTitle =
      umbriel::resolveWindowRules(config, "foot", "Small Picture", std::nullopt, ContentType::None, {}, 0);
  CHECK(secondTitle.defaultFloating && *secondTitle.defaultFloating);
  const auto otherTitle =
      umbriel::resolveWindowRules(config, "foot", "Huge Picture", std::nullopt, ContentType::None, {}, 0);
  CHECK(!otherTitle.defaultFloating);

  const auto firstTag =
      umbriel::resolveWindowRules(config, "foot", std::nullopt, "media-player", ContentType::None, {}, 0);
  CHECK(firstTag.defaultMaximize && *firstTag.defaultMaximize);
  const auto secondTag = umbriel::resolveWindowRules(config, "foot", std::nullopt, "picture", ContentType::None, {}, 0);
  CHECK(secondTag.defaultMaximize && *secondTag.defaultMaximize);
  const auto otherTag = umbriel::resolveWindowRules(config, "foot", std::nullopt, "media", ContentType::None, {}, 0);
  CHECK(!otherTag.defaultMaximize);
}

UMBRIEL_TEST(windowRulesMatchSandboxEngineOnlyInsideASecurityContext) {
  Config config;

  WindowRule exampleSandbox;
  exampleSandbox.sandboxEnginePatterns.add("^org\\.example\\.sandbox$");
  exampleSandbox.blockCapture = true;
  config.windowRules.push_back(std::move(exampleSandbox));

  WindowRule anySandbox;
  anySandbox.sandboxEnginePatterns.add("flatpak");
  anySandbox.sandboxEnginePatterns.add("example");
  anySandbox.opacity = 0.9;
  config.windowRules.push_back(std::move(anySandbox));

  const auto resolve = [&](std::optional<std::string_view> engine) {
    return umbriel::resolveWindowRules(
        config, "foot", std::nullopt, std::nullopt, ContentType::None, {}, 0, nullptr, std::nullopt, engine
    );
  };

  const auto inExampleSandbox = resolve("org.example.sandbox");
  CHECK(inExampleSandbox.blockCapture && *inExampleSandbox.blockCapture);
  CHECK(inExampleSandbox.opacity && *inExampleSandbox.opacity == 0.9);

  // Like the other window-rule patterns, an unanchored one matches any part of the engine.
  const auto inFlatpak = resolve("org.flatpak");
  CHECK(!inFlatpak.blockCapture);
  CHECK(inFlatpak.opacity && *inFlatpak.opacity == 0.9);

  // A client outside any security context matches no sandbox_engine selector.
  const auto unsandboxed = resolve(std::nullopt);
  CHECK(!unsandboxed.blockCapture);
  CHECK(!unsandboxed.opacity);

  // The other selectors still apply alongside it.
  config.windowRules[0].appIdPatterns.add("^firefox$");
  CHECK(!resolve("org.example.sandbox").blockCapture);
}

UMBRIEL_TEST(windowRulesMatchEmptyIdentityOnlyWhenTheClientSetIt) {
  Config config;

  WindowRule blankTitle;
  blankTitle.titlePatterns.add("^$");
  blankTitle.defaultFloating = true;
  config.windowRules.push_back(std::move(blankTitle));

  WindowRule blankAppId;
  blankAppId.appIdPatterns.add("^$");
  blankAppId.opacity = 0.5;
  config.windowRules.push_back(std::move(blankAppId));

  WindowRule blankTag;
  blankTag.xdgTagPatterns.add("^$");
  blankTag.defaultMaximize = true;
  config.windowRules.push_back(std::move(blankTag));

  // A window whose title, app ID, and tag are all set to the empty string.
  const auto allEmpty = umbriel::resolveWindowRules(config, "", "", "", ContentType::None, {}, 0);
  CHECK(allEmpty.defaultFloating && *allEmpty.defaultFloating);
  CHECK(allEmpty.opacity && *allEmpty.opacity == 0.5);
  CHECK(allEmpty.defaultMaximize && *allEmpty.defaultMaximize);

  // A window that never sent any of them matches nothing: an unset value is not an empty one.
  const auto allUnset =
      umbriel::resolveWindowRules(config, std::nullopt, std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!allUnset.defaultFloating);
  CHECK(!allUnset.opacity);
  CHECK(!allUnset.defaultMaximize);

  // Selectors are independent: an empty title matches while a non-empty app ID and an unset tag do not.
  const auto emptyTitleOnly =
      umbriel::resolveWindowRules(config, "firefox", "", std::nullopt, ContentType::None, {}, 0);
  CHECK(emptyTitleOnly.defaultFloating && *emptyTitleOnly.defaultFloating);
  CHECK(!emptyTitleOnly.opacity);
  CHECK(!emptyTitleOnly.defaultMaximize);
}

UMBRIEL_TEST(windowRuleInitialTitleIsIndependentOfTheCurrentTitle) {
  Config config;

  WindowRule popup;
  popup.initialTitlePatterns.add("^Untitled$");
  popup.defaultFloating = true;
  config.windowRules.push_back(std::move(popup));

  WindowRule both;
  both.initialTitlePatterns.add("^Untitled$");
  both.titlePatterns.add("^Sign in$");
  both.opacity = 0.5;
  config.windowRules.push_back(std::move(both));

  const auto resolve = [&](const char* title, const char* initialTitle) {
    return umbriel::resolveWindowRules(
        config, "browser", umbriel::ruleText(title), std::nullopt, ContentType::None, {}, 0, nullptr,
        umbriel::ruleText(initialTitle)
    );
  };
  const auto opening = resolve("Untitled", "Untitled");
  CHECK(opening.defaultFloating == true);
  CHECK(!opening.opacity);
  const auto retitled = resolve("Sign in", "Untitled");
  CHECK(retitled.defaultFloating == true);
  CHECK(retitled.opacity == 0.5);
  CHECK(!resolve("Untitled", "Sign in").defaultFloating);
  CHECK(!resolve("Untitled", nullptr).defaultFloating);
  // Only rules on the current title wait for a late one.
  config.windowRules.pop_back();
  CHECK(!umbriel::anyWindowRuleHasTitlePattern(config));
}

UMBRIEL_TEST(windowRulesMatchLayout) {
  Config config;
  WindowRule all;
  all.opacity = 0.8;
  config.windowRules.push_back(all);
  WindowRule stacking;
  stacking.matchLayouts = {LayoutMode::Stacking};
  stacking.titleBar = umbriel::TitleBarMode::Forced;
  stacking.opacity = 0.5;
  config.windowRules.push_back(stacking);
  WindowRule tiled;
  tiled.matchLayouts = {LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master};
  tiled.titleBar = umbriel::TitleBarMode::Off;
  config.windowRules.push_back(tiled);

  const auto resolve = [&](std::optional<LayoutMode> layout, bool floating) {
    return umbriel::resolveWindowRules(
        config, "app", std::nullopt, std::nullopt, ContentType::None, {.floating = floating, .layout = layout}, 0
    );
  };
  for (const bool floating : {false, true}) {
    for (const auto mode : {LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master}) {
      const auto rule = resolve(mode, floating);
      CHECK_EQ(rule.titleBar, umbriel::TitleBarMode::Off);
      CHECK_EQ(rule.opacity, 0.8);
    }
    const auto rule = resolve(LayoutMode::Stacking, floating);
    CHECK_EQ(rule.titleBar, umbriel::TitleBarMode::Forced);
    CHECK_EQ(rule.opacity, 0.5);
  }
  const auto unassigned = resolve(std::nullopt, false);
  CHECK(!unassigned.titleBar);
  CHECK_EQ(unassigned.opacity, 0.8);

  config.windowRules.back().matchLayouts.clear();
  CHECK_EQ(resolve(LayoutMode::Stacking, true).titleBar, umbriel::TitleBarMode::Off);
}

UMBRIEL_TEST(windowRulesMatchIsAlone) {
  Config config;

  WindowRule aloneOnly;
  aloneOnly.appIdPatterns.add("^player$");
  aloneOnly.matchAlone = true;
  aloneOnly.defaultMaximize = true;
  config.windowRules.push_back(std::move(aloneOnly));

  WindowRule notAloneOnly;
  notAloneOnly.appIdPatterns.add("^player$");
  notAloneOnly.matchAlone = false;
  notAloneOnly.defaultFloating = true;
  config.windowRules.push_back(std::move(notAloneOnly));

  // Alone windows take the is_alone=true rule and skip the is_alone=false one.
  const auto alone =
      umbriel::resolveWindowRules(config, "player", std::nullopt, std::nullopt, ContentType::None, {.alone = true}, 0);
  CHECK(alone.defaultMaximize && *alone.defaultMaximize);
  CHECK(!alone.defaultFloating);

  // Windows that are not alone skip the is_alone=true rule and take the is_alone=false one.
  const auto notAlone =
      umbriel::resolveWindowRules(config, "player", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(notAlone.defaultFloating && *notAlone.defaultFloating);
  CHECK(!notAlone.defaultMaximize);

  // A rule without the selector matches regardless of being alone.
  WindowRule anyState;
  anyState.appIdPatterns.add("^worker$");
  anyState.defaultPinned = true;
  config.windowRules.push_back(std::move(anyState));

  const auto anyStateAlone =
      umbriel::resolveWindowRules(config, "worker", std::nullopt, std::nullopt, ContentType::None, {.alone = true}, 0);
  CHECK(anyStateAlone.defaultPinned && *anyStateAlone.defaultPinned);
  const auto anyStateNotAlone =
      umbriel::resolveWindowRules(config, "worker", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(anyStateNotAlone.defaultPinned && *anyStateNotAlone.defaultPinned);
}

UMBRIEL_TEST(windowRulesMatchIsOnlyWindow) {
  Config config;

  WindowRule onlyRule;
  onlyRule.appIdPatterns.add("^player$");
  onlyRule.matchOnlyWindow = true;
  onlyRule.borderWidth = 0;
  config.windowRules.push_back(std::move(onlyRule));

  WindowRule sharedRule;
  sharedRule.appIdPatterns.add("^player$");
  sharedRule.matchOnlyWindow = false;
  sharedRule.borderWidth = 4;
  config.windowRules.push_back(std::move(sharedRule));

  // Nothing else on the workspace: the is_only_window=true rule applies.
  const auto solo = umbriel::resolveWindowRules(
      config, "player", std::nullopt, std::nullopt, ContentType::None, {.alone = true, .onlyWindow = true}, 0
  );
  CHECK(solo.borderWidth && *solo.borderWidth == 0);

  // A float beside a tile: still alone in the layout, so is_alone keeps holding, but no longer the only window.
  const auto tiledBesideFloat = umbriel::resolveWindowRules(
      config, "player", std::nullopt, std::nullopt, ContentType::None, {.alone = true, .onlyWindow = false}, 0
  );
  CHECK(tiledBesideFloat.borderWidth && *tiledBesideFloat.borderWidth == 4);

  // The selector is independent: a rule carrying only is_alone matches in both states.
  WindowRule aloneRule;
  aloneRule.appIdPatterns.add("^player$");
  aloneRule.matchAlone = true;
  aloneRule.defaultMaximize = true;
  config.windowRules.push_back(std::move(aloneRule));

  const auto aloneBesideFloat = umbriel::resolveWindowRules(
      config, "player", std::nullopt, std::nullopt, ContentType::None, {.alone = true, .onlyWindow = false}, 0
  );
  CHECK(aloneBesideFloat.defaultMaximize && *aloneBesideFloat.defaultMaximize);
}

UMBRIEL_TEST(windowRulesMatchIsDialog) {
  Config config;

  WindowRule dialogRule;
  dialogRule.appIdPatterns.add("^editor$");
  dialogRule.matchDialog = true;
  dialogRule.attachToParent = false;
  config.windowRules.push_back(std::move(dialogRule));

  const auto dialog =
      umbriel::resolveWindowRules(config, "editor", std::nullopt, std::nullopt, ContentType::None, {.dialog = true}, 0);
  CHECK(dialog.attachToParent && !*dialog.attachToParent);

  const auto toplevel =
      umbriel::resolveWindowRules(config, "editor", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!toplevel.attachToParent);
}

UMBRIEL_TEST(windowRulesMatchIsCastTarget) {
  Config config;

  // The point of the selector: mark the window someone is watching, and only that one.
  WindowRule castRule;
  castRule.matchCastTarget = true;
  castRule.borderWidth = 5;
  castRule.borderColorFocused = std::array<float, 4>{0.25F, 0.75F, 0.25F, 1.0F};
  config.windowRules.push_back(std::move(castRule));

  const auto cast = umbriel::resolveWindowRules(
      config, "browser", std::nullopt, std::nullopt, ContentType::None, {.castTarget = true}, 0
  );
  CHECK(cast.borderWidth && *cast.borderWidth == 5);
  CHECK(cast.borderColorFocused.has_value());

  const auto notCast =
      umbriel::resolveWindowRules(config, "browser", std::nullopt, std::nullopt, ContentType::None, {}, 0);
  CHECK(!notCast.borderWidth);
  CHECK(!notCast.borderColorFocused);
}

UMBRIEL_TEST(windowVrrRuleOverridesTheOutputPolicy) {
  CHECK(umbriel::effectiveVrrEnabled(VrrMode::Disabled, false, VrrMode::Always, false));
  CHECK(!umbriel::effectiveVrrEnabled(VrrMode::Always, false, VrrMode::Disabled, false));
  CHECK(!umbriel::effectiveVrrEnabled(VrrMode::Disabled, false, VrrMode::Fullscreen, false));
  CHECK(umbriel::effectiveVrrEnabled(VrrMode::Disabled, false, VrrMode::Fullscreen, true));
  CHECK(umbriel::effectiveVrrEnabled(VrrMode::Fullscreen, true, std::nullopt, false));
}

UMBRIEL_TEST(tearingRequiresTheOutputGateAndUsesTheWindowOverride) {
  CHECK(!umbriel::tearingEnabled(false, std::nullopt, true));
  CHECK(!umbriel::tearingEnabled(false, true, true));
  CHECK(umbriel::tearingEnabled(true, std::nullopt, true));
  CHECK(!umbriel::tearingEnabled(true, std::nullopt, false));
  CHECK(umbriel::tearingEnabled(true, true, false));
  CHECK(!umbriel::tearingEnabled(true, false, true));
}

UMBRIEL_TEST(layerRulesMergeMatchingFieldsInOrder) {
  Config config;

  LayerRule first;
  first.namespacePatterns.add("^panel$");
  first.blur = true;
  first.ignoreAlpha = 0.2;
  first.blockCapture = true;
  config.layerRules.push_back(std::move(first));

  LayerRule second;
  second.namespacePatterns.add("^panel$");
  second.ignoreAlpha = 0.75;
  second.optimized = true;
  second.blockCapture = false;
  config.layerRules.push_back(std::move(second));

  const auto resolved = umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, 0);
  CHECK(resolved.blur && *resolved.blur);
  CHECK(resolved.ignoreAlpha && *resolved.ignoreAlpha == 0.75);
  CHECK(resolved.optimized && *resolved.optimized);
  CHECK(resolved.blockCapture && !*resolved.blockCapture);

  const auto unmatched = umbriel::resolveLayerRules(config, "wallpaper", umbriel::LayerShellLayer::Top, 0);
  CHECK(!unmatched.blur);
  CHECK(!unmatched.ignoreAlpha);
  CHECK(!unmatched.optimized);
  CHECK(!unmatched.blockCapture);

  LayerRule blank;
  blank.namespacePatterns.add("^$");
  blank.blur = true;
  config.layerRules.push_back(std::move(blank));

  // Layer surfaces name themselves at creation, so an empty namespace is a value a rule can match.
  const auto blankNamespace = umbriel::resolveLayerRules(config, "", umbriel::LayerShellLayer::Top, 0);
  CHECK(blankNamespace.blur && *blankNamespace.blur);
  CHECK(!umbriel::resolveLayerRules(config, std::nullopt, umbriel::LayerShellLayer::Top, 0).blur);
}

UMBRIEL_TEST(layerRulesAcceptSeveralNamespacePatterns) {
  Config config;

  LayerRule panels;
  panels.namespacePatterns.add("^panel$");
  panels.namespacePatterns.add("^bar$");
  panels.blur = true;
  config.layerRules.push_back(std::move(panels));

  CHECK(umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, 0).blur.has_value());
  CHECK(umbriel::resolveLayerRules(config, "bar", umbriel::LayerShellLayer::Top, 0).blur.has_value());
  CHECK(!umbriel::resolveLayerRules(config, "dock", umbriel::LayerShellLayer::Top, 0).blur.has_value());
}

UMBRIEL_TEST(layerRulesMatchLayerAndStartupSelectors) {
  Config config;

  LayerRule topPanel;
  topPanel.namespacePatterns.add("^panel$");
  topPanel.matchLayer = umbriel::LayerShellLayer::Top;
  topPanel.blur = true;
  config.layerRules.push_back(std::move(topPanel));

  LayerRule duringStartup;
  duringStartup.matchAtStartup = true;
  duringStartup.optimized = true;
  config.layerRules.push_back(std::move(duringStartup));

  const auto topAtStartup = umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, 0);
  CHECK(topAtStartup.blur && *topAtStartup.blur);
  CHECK(topAtStartup.optimized && *topAtStartup.optimized);

  CHECK(!umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Overlay, 0).blur);

  const auto afterStartup =
      umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, umbriel::kStartupRuleDurationMs);
  CHECK(afterStartup.blur && *afterStartup.blur);
  CHECK(!afterStartup.optimized);
}

UMBRIEL_TEST(layerRuleStartupBoundaryFlipsForExistingSurface) {
  Config config;

  LayerRule duringStartup;
  duringStartup.matchAtStartup = true;
  duringStartup.optimized = true;
  config.layerRules.push_back(std::move(duringStartup));

  LayerRule afterStartup;
  afterStartup.matchAtStartup = false;
  afterStartup.blur = true;
  config.layerRules.push_back(std::move(afterStartup));

  // The startup timer re-resolves surfaces that are still alive, so the same panel crossing the boundary must drop the
  // startup-only rule and pick the opposite one without a layer change or client restart.
  const auto during =
      umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, umbriel::kStartupRuleDurationMs - 1);
  CHECK(during.optimized && *during.optimized);
  CHECK(!during.blur);

  const auto past =
      umbriel::resolveLayerRules(config, "panel", umbriel::LayerShellLayer::Top, umbriel::kStartupRuleDurationMs);
  CHECK(!past.optimized);
  CHECK(past.blur && *past.blur);
}

UMBRIEL_TEST(securityContextRulesAcceptSeveralPatternsPerSelector) {
  Config config;

  SecurityContextRule grants;
  grants.sandboxEnginePatterns.add("^org\\.flatpak$");
  grants.sandboxEnginePatterns.add("^org\\.snap$");
  grants.appIdPatterns.add("^org\\.example\\.Bar$");
  grants.appIdPatterns.add("^org\\.example\\.Baz$");
  grants.allowGlobals = {"zwlr_layer_shell_v1"};
  config.securityContextRules.push_back(std::move(grants));

  const auto grantsFor = [&](const char* engine, const char* appId) {
    return umbriel::securityContextRuleGlobals(config, engine, appId);
  };

  CHECK(grantsFor("org.snap", "org.example.Baz") == std::vector<std::string>{"zwlr_layer_shell_v1"});
  CHECK(grantsFor("org.snap", "org.example.Other").empty());
  CHECK(grantsFor("org.other", "org.example.Baz").empty());
}

UMBRIEL_TEST(securityContextRulesGrantGlobalsByMetadata) {
  Config config;

  SecurityContextRule scoped;
  scoped.sandboxEnginePatterns.add("^org\\.flatpak$");
  scoped.appIdPatterns.add("^org\\.example\\.Bar$");
  scoped.allowGlobals = {"zwlr_layer_shell_v1"};
  config.securityContextRules.push_back(std::move(scoped));

  SecurityContextRule wildcard;
  wildcard.allowGlobals = {"ext_idle_notifier_v1"};
  config.securityContextRules.push_back(std::move(wildcard));

  SecurityContextRule partial;
  partial.appIdPatterns.add("example");
  partial.allowGlobals = {"zwlr_screencopy_manager_v1"};
  config.securityContextRules.push_back(std::move(partial));

  const auto grants = [&](const char* engine, const char* appId, std::string_view global) {
    const std::vector<std::string> globals = umbriel::securityContextRuleGlobals(config, engine, appId);
    return std::ranges::find(globals, global) != globals.end();
  };

  CHECK(grants("org.flatpak", "org.example.Bar", "zwlr_layer_shell_v1"));
  // Every specified match key must hold.
  CHECK(!grants("org.flatpak", "org.example.Other", "zwlr_layer_shell_v1"));
  CHECK(!grants("waypak", "org.example.Bar", "zwlr_layer_shell_v1"));
  // Absent metadata never satisfies a pattern.
  CHECK(!grants(nullptr, "org.example.Bar", "zwlr_layer_shell_v1"));
  // A rule without match keys applies to every client, but only for its own globals.
  CHECK(grants(nullptr, nullptr, "ext_idle_notifier_v1"));
  CHECK_EQ(umbriel::securityContextRuleGlobals(config, nullptr, nullptr).size(), size_t{1});
  // The whole value must match; a substring is not enough.
  CHECK(!grants("org.flatpak", "org.example.Bar", "zwlr_screencopy_manager_v1"));
  CHECK(grants(nullptr, "example", "zwlr_screencopy_manager_v1"));
  // Matching rules pool their globals.
  CHECK_EQ(umbriel::securityContextRuleGlobals(config, "org.flatpak", "org.example.Bar").size(), size_t{2});
}

UMBRIEL_TEST(pointerConfinementLastMatchingRuleWins) {
  Config config;
  const auto resolve = [&](bool focused) {
    return umbriel::resolveWindowRules(
        config, "game", "menu", std::nullopt, ContentType::None, {.focused = focused}, 0
    );
  };
  CHECK(!resolve(true).confinePointer.has_value());
  WindowRule enabled;
  enabled.confinePointer = true;
  config.windowRules.push_back(enabled);
  CHECK(resolve(true).confinePointer.value_or(false));
  WindowRule disabled;
  disabled.matchFocused = true;
  disabled.confinePointer = false;
  config.windowRules.push_back(disabled);
  CHECK(resolve(true).confinePointer.has_value());
  CHECK(!*resolve(true).confinePointer);
  CHECK(resolve(false).confinePointer.value_or(false));
  config.windowRules.emplace_back();
  CHECK(!resolve(true).confinePointer.value_or(true));
  CHECK(resolve(false).confinePointer.value_or(false));
}

UMBRIEL_TEST(backgroundRenderLastMatchingRuleWins) {
  Config config;
  const auto resolve = [&](std::string_view appId) {
    return umbriel::resolveWindowRules(config, appId, "video", std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve("firefox").backgroundRender.has_value());
  WindowRule enabled;
  enabled.appIdPatterns.add("^firefox$");
  enabled.backgroundRender = true;
  config.windowRules.push_back(enabled);
  CHECK(resolve("firefox").backgroundRender.value_or(false));
  CHECK(!resolve("kitty").backgroundRender.has_value());
  WindowRule disabled;
  disabled.backgroundRender = false;
  config.windowRules.push_back(disabled);
  CHECK(resolve("firefox").backgroundRender.has_value());
  CHECK(!*resolve("firefox").backgroundRender);
}

UMBRIEL_TEST(blockCaptureLastMatchingRuleWins) {
  Config config;
  const auto resolve = [&](std::string_view appId) {
    return umbriel::resolveWindowRules(config, appId, "private", std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve("secret").blockCapture.has_value());
  WindowRule enabled;
  enabled.appIdPatterns.add("^secret$");
  enabled.blockCapture = true;
  config.windowRules.push_back(enabled);
  CHECK(resolve("secret").blockCapture.value_or(false));
  CHECK(!resolve("editor").blockCapture.has_value());
  WindowRule disabled;
  disabled.blockCapture = false;
  config.windowRules.push_back(disabled);
  CHECK(resolve("secret").blockCapture.has_value());
  CHECK(!*resolve("secret").blockCapture);
}

UMBRIEL_TEST(blockMoveLastMatchingRuleWins) {
  Config config;
  const auto resolve = [&](std::string_view appId) {
    return umbriel::resolveWindowRules(config, appId, "private", std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve("secret").blockMove.has_value());
  WindowRule enabled;
  enabled.appIdPatterns.add("^secret$");
  enabled.blockMove = true;
  config.windowRules.push_back(enabled);
  CHECK(resolve("secret").blockMove.value_or(false));
  CHECK(!resolve("editor").blockMove.has_value());
  WindowRule disabled;
  disabled.blockMove = false;
  config.windowRules.push_back(disabled);
  CHECK(resolve("secret").blockMove.has_value());
  CHECK(!*resolve("secret").blockMove);
}

UMBRIEL_TEST(titleBarAutoResetsAnEarlierOverride) {
  Config config;
  const auto resolve = [&] {
    return umbriel::resolveWindowRules(config, "editor", "file", std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve().titleBar.has_value());
  WindowRule rule;
  rule.titleBar = umbriel::TitleBarMode::Forced;
  config.windowRules.push_back(rule);
  CHECK_EQ(resolve().titleBar, umbriel::TitleBarMode::Forced);
  rule.titleBar = umbriel::TitleBarMode::Off;
  config.windowRules.push_back(rule);
  CHECK_EQ(resolve().titleBar, umbriel::TitleBarMode::Off);
  rule.titleBar = umbriel::TitleBarMode::On;
  config.windowRules.push_back(rule);
  CHECK_EQ(resolve().titleBar, umbriel::TitleBarMode::On);
  config.windowRules.emplace_back();
  CHECK_EQ(resolve().titleBar, umbriel::TitleBarMode::On);
  WindowRule other = rule;
  other.titleBar = umbriel::TitleBarMode::Forced;
  CHECK(!(rule == other));
}

UMBRIEL_TEST(maximizedToEdgesSelectsCurrentState) {
  Config config;
  WindowRule restored;
  restored.matchMaximizedToEdges = false;
  restored.titleBar = umbriel::TitleBarMode::Forced;
  config.windowRules.push_back(std::move(restored));
  WindowRule maximized;
  maximized.matchMaximizedToEdges = true;
  maximized.titleBar = umbriel::TitleBarMode::Off;
  config.windowRules.push_back(std::move(maximized));
  const auto normal = umbriel::resolveWindowRules(config, "app", "title", std::nullopt, ContentType::None, {}, 0);
  CHECK(normal.titleBar == umbriel::TitleBarMode::Forced);
  const auto edges = umbriel::resolveWindowRules(
      config, "app", "title", std::nullopt, ContentType::None, {.maximizedToEdges = true}, 0
  );
  CHECK(edges.titleBar == umbriel::TitleBarMode::Off);
}

UMBRIEL_TEST(scratchpadLayoutDefaultsToStackingAndTakesItsOwnOverrides) {
  Config config;
  config.layout.mode = LayoutMode::Dwindle;
  config.layout.gap = 7;
  const umbriel::ResolvedLayoutConfig implicit = umbriel::resolveScratchpadLayout(config, "default");
  CHECK(implicit.mode == LayoutMode::Stacking);
  CHECK_EQ(implicit.gap, 7);

  umbriel::ScratchpadConfig tiles;
  tiles.name = "tiles";
  tiles.layout.mode = LayoutMode::Master;
  tiles.layout.gap = 3;
  config.scratchpads.push_back(std::move(tiles));
  const umbriel::ResolvedLayoutConfig resolved = umbriel::resolveScratchpadLayout(config, "tiles");
  CHECK(resolved.mode == LayoutMode::Master);
  CHECK_EQ(resolved.gap, 3);
  CHECK_EQ(resolved.totalGap, 3 + 2 * config.appearance.totalBorderWidth());
}

UMBRIEL_TEST(windowedFullscreenRuleMatchesAppsAndAllowsFalseOverrides) {
  Config config;
  const auto resolve = [&](std::string_view appId, std::string_view title) {
    return umbriel::resolveWindowRules(config, appId, title, std::nullopt, ContentType::None, {}, 0);
  };
  CHECK(!resolve("player", "video").windowedFullscreen.has_value());
  WindowRule enabled;
  enabled.appIdPatterns.add("^player$");
  enabled.windowedFullscreen = true;
  config.windowRules.push_back(enabled);
  CHECK(resolve("player", "video").windowedFullscreen.value_or(false));
  CHECK(!resolve("other", "video").windowedFullscreen.has_value());
  WindowRule disabled;
  disabled.appIdPatterns.add("^player$");
  disabled.titlePatterns.add("^presentation$");
  disabled.windowedFullscreen = false;
  config.windowRules.push_back(disabled);
  CHECK(resolve("player", "presentation").windowedFullscreen.has_value());
  CHECK(!*resolve("player", "presentation").windowedFullscreen);
  CHECK(resolve("player", "video").windowedFullscreen.value_or(false));
  config.windowRules.emplace_back();
  CHECK(!resolve("player", "presentation").windowedFullscreen.value_or(true));
  CHECK(resolve("player", "video").windowedFullscreen.value_or(false));
}

UMBRIEL_TEST(windowRuleMatchingCapsOverlongClientTitles) {
  Config config;
  WindowRule prefixRule;
  prefixRule.titlePatterns.add("needle");
  prefixRule.defaultFloating = true;
  config.windowRules.push_back(std::move(prefixRule));

  const std::string earlyTitle = "needle" + std::string(4096, 'a');
  const auto early = umbriel::resolveWindowRules(config, "app", earlyTitle, std::nullopt, ContentType::None, {}, 0);
  CHECK(early.defaultFloating.value_or(false));

  const std::string lateTitle = std::string(2048, 'a') + "needle";
  const auto late = umbriel::resolveWindowRules(config, "app", lateTitle, std::nullopt, ContentType::None, {}, 0);
  CHECK(!late.defaultFloating.has_value());
}

int main() { return RUN_TESTS(); }
