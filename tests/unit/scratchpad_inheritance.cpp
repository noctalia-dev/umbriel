#include "view/scratchpad_inheritance.h"

#include "check.h"

using umbriel::allowsScratchpadInheritance;
using umbriel::sameScratchpadApplication;

UMBRIEL_TEST(requireMatchingProtocolProcessAndAppId) {
  CHECK(sameScratchpadApplication({123, "app", false}, {123, "app", false}));
  CHECK(sameScratchpadApplication({123, "app", true}, {123, "app", true}));
  CHECK(!sameScratchpadApplication({123, "app", true}, {123, "app", false}));
  CHECK(!sameScratchpadApplication({123, "app", false}, {456, "app", false}));
  CHECK(!sameScratchpadApplication({123, "app", false}, {123, "other", false}));
  CHECK(!sameScratchpadApplication({-1, "app", false}, {-1, "app", false}));
  CHECK(!sameScratchpadApplication({0, "app", false}, {0, "app", false}));
  CHECK(!sameScratchpadApplication({123, nullptr, false}, {123, "app", false}));
  CHECK(!sameScratchpadApplication({123, "app", false}, {123, nullptr, false}));
  CHECK(!sameScratchpadApplication({123, "", false}, {123, "", false}));
}

UMBRIEL_TEST(inheritanceYieldsToExplicitDestinations) {
  umbriel::ResolvedWindowRule rule;
  CHECK(!allowsScratchpadInheritance(rule));
  rule.inheritScratchpad = false;
  CHECK(!allowsScratchpadInheritance(rule));
  rule.inheritScratchpad = true;
  rule.defaultFloating = true;
  CHECK(allowsScratchpadInheritance(rule));
  rule.defaultScratchpad = "other";
  CHECK(!allowsScratchpadInheritance(rule));
  rule.defaultScratchpad.reset();
  rule.defaultOutput = "DP-1";
  CHECK(!allowsScratchpadInheritance(rule));
  rule.defaultOutput.reset();
  rule.defaultWorkspace = umbriel::WorkspaceName{"other"};
  CHECK(!allowsScratchpadInheritance(rule));
  rule.defaultWorkspace.reset();
  rule.defaultPinned = true;
  CHECK(!allowsScratchpadInheritance(rule));
  rule.defaultPinned = false;
  CHECK(allowsScratchpadInheritance(rule));
}

int main() { return RUN_TESTS(); }
