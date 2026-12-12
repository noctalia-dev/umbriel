#include "view/scratchpad_inheritance.h"

#include "check.h"

using umbriel::allowsScratchpadInheritance;
using umbriel::sameXwaylandApplication;

UMBRIEL_TEST(requireKnownMatchingProcessAndClass) {
  CHECK(sameXwaylandApplication(123, "app", 123, "app"));
  CHECK(!sameXwaylandApplication(123, "app", 456, "app"));
  CHECK(!sameXwaylandApplication(123, "app", 123, "other"));
  CHECK(!sameXwaylandApplication(-1, "app", -1, "app"));
  CHECK(!sameXwaylandApplication(0, "app", 0, "app"));
  CHECK(!sameXwaylandApplication(123, nullptr, 123, "app"));
  CHECK(!sameXwaylandApplication(123, "app", 123, nullptr));
  CHECK(!sameXwaylandApplication(123, "", 123, ""));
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
