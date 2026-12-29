#include "config/keybind_parse.h"

#include "check.h"

// clang-format off
// See the note in keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include <wlr/types/wlr_keyboard.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <variant>
#include <vector>

using umbriel::ActionArgKind;
using umbriel::ActionSpec;
using umbriel::Keybind;
using umbriel::KeybindAction;
using umbriel::parseAction;
using umbriel::parseChord;
using umbriel::WheelDirection;

namespace {

  Keybind chord(std::string_view text) {
    Keybind bind;
    CHECK(parseChord(text, bind));
    return bind;
  }

} // namespace

// parseChord: modifiers
UMBRIEL_TEST(parsesEveryModifierToken) {
  CHECK(chord("Mod+a").useMod);
  CHECK_EQ(chord("Shift+a").modifiers, uint32_t{WLR_MODIFIER_SHIFT});
  CHECK_EQ(chord("Ctrl+a").modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(chord("Control+a").modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(chord("Alt+a").modifiers, uint32_t{WLR_MODIFIER_ALT});
  CHECK_EQ(chord("Super+a").modifiers, uint32_t{WLR_MODIFIER_LOGO});
  CHECK_EQ(chord("Logo+a").modifiers, uint32_t{WLR_MODIFIER_LOGO});
  CHECK_EQ(chord("Win+a").modifiers, uint32_t{WLR_MODIFIER_LOGO});
}

UMBRIEL_TEST(modifierTokensAreCaseInsensitive) {
  CHECK_EQ(chord("SHIFT+a").modifiers, chord("shift+a").modifiers);
  CHECK_EQ(chord("CtRl+a").modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK(chord("MOD+a").useMod);
}

UMBRIEL_TEST(modIsDistinctFromExplicitSuper) {
  const Keybind withMod = chord("Mod+a");
  const Keybind withSuper = chord("Super+a");
  CHECK(withMod.useMod);
  CHECK_EQ(withMod.modifiers, uint32_t{0});
  CHECK(!withSuper.useMod);
  CHECK_EQ(withSuper.modifiers, uint32_t{WLR_MODIFIER_LOGO});
}
UMBRIEL_TEST(parsesModifierOnlyBinds) {
  const Keybind withMod = chord("Mod");
  CHECK(withMod.modifierOnly);
  CHECK(withMod.useMod);
  CHECK_EQ(withMod.keysym, uint32_t{0});
  CHECK(!withMod.repeat);

  CHECK_EQ(chord("Shift").modifiers, uint32_t{WLR_MODIFIER_SHIFT});
  CHECK_EQ(chord("Ctrl").modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(chord("Control").modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(chord("Alt").modifiers, uint32_t{WLR_MODIFIER_ALT});
  CHECK_EQ(chord("Super").modifiers, uint32_t{WLR_MODIFIER_LOGO});
  CHECK_EQ(chord("Logo").modifiers, uint32_t{WLR_MODIFIER_LOGO});
  CHECK_EQ(chord("Win").modifiers, uint32_t{WLR_MODIFIER_LOGO});
}

UMBRIEL_TEST(rejectsModifierOnlyCombinations) {
  Keybind bind;
  CHECK(!parseChord("Ctrl+Alt", bind));
  CHECK(!parseChord("Mod+Shift", bind));
}

UMBRIEL_TEST(combinesMultipleModifiers) {
  const Keybind bind = chord("Mod+Ctrl+Shift+q");
  CHECK(bind.useMod);
  CHECK_EQ(bind.modifiers, uint32_t{WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT});
  CHECK_EQ(bind.keysym, uint32_t{XKB_KEY_q});
}

// parseChord: keys
UMBRIEL_TEST(keysymsAreLowercased) {
  CHECK_EQ(chord("Mod+A").keysym, uint32_t{XKB_KEY_a});
  CHECK_EQ(chord("Mod+a").keysym, uint32_t{XKB_KEY_a});
}

UMBRIEL_TEST(parsesNamedAndBareKeys) {
  CHECK_EQ(chord("Escape").keysym, uint32_t{XKB_KEY_Escape});
  CHECK_EQ(chord("Mod+Return").keysym, uint32_t{XKB_KEY_Return});
  CHECK_EQ(chord("Mod+comma").keysym, uint32_t{XKB_KEY_comma});
  CHECK_EQ(chord("Mod+F11").keysym, uint32_t{XKB_KEY_F11});
  CHECK_EQ(chord("Mod+KP_1").keysym, uint32_t{XKB_KEY_KP_1});
}

UMBRIEL_TEST(parsesXf86KeysWithModifiers) {
  CHECK_EQ(chord("XF86AudioMute").keysym, uint32_t{XKB_KEY_XF86AudioMute});

  const Keybind modMute = chord("Mod+XF86AudioMute");
  CHECK(modMute.useMod);
  CHECK_EQ(modMute.keysym, uint32_t{XKB_KEY_XF86AudioMute});

  const Keybind modifiedPlay = chord("Ctrl+Shift+XF86AudioPlay");
  CHECK_EQ(modifiedPlay.modifiers, uint32_t{WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT});
  CHECK_EQ(modifiedPlay.keysym, uint32_t{XKB_KEY_XF86AudioPlay});
}

UMBRIEL_TEST(rejectsUnknownKeysyms) {
  Keybind bind;
  CHECK(!parseChord("Mod+NotAKey", bind));
  CHECK(!parseChord("Mod+", bind));
  CHECK(!parseChord("+a", bind));
  CHECK(!parseChord("Mod++a", bind));
  CHECK(!parseChord("", bind));
  CHECK(!parseChord("Bogus+a", bind)); // unknown modifier
}

UMBRIEL_TEST(failedParseLeavesBindDefaulted) {
  Keybind bind;
  CHECK(parseChord("Mod+Shift+a", bind));
  CHECK(!parseChord("Mod+NotAKey", bind));
  CHECK_EQ(bind.modifiers, uint32_t{0});
  CHECK_EQ(bind.keysym, uint32_t{0});
  CHECK(!bind.useMod);
  CHECK(!bind.modifierOnly);
}

// parseChord: wheel and mouse
UMBRIEL_TEST(parsesWheelDirections) {
  CHECK(chord("Mod+WheelUp").wheel == WheelDirection::Up);
  CHECK(chord("Mod+WheelDown").wheel == WheelDirection::Down);
  CHECK(chord("Mod+WheelLeft").wheel == WheelDirection::Left);
  CHECK(chord("Mod+wheelright").wheel == WheelDirection::Right);
  CHECK_EQ(chord("Mod+WheelUp").keysym, uint32_t{0});
}

UMBRIEL_TEST(parsesMouseButtons) {
  CHECK_EQ(chord("Mod+MouseLeft").mouseButton, uint32_t{BTN_LEFT});
  CHECK_EQ(chord("Mod+MouseRight").mouseButton, uint32_t{BTN_RIGHT});
  CHECK_EQ(chord("Mod+MouseMiddle").mouseButton, uint32_t{BTN_MIDDLE});
  CHECK_EQ(chord("Mod+MouseBack").mouseButton, uint32_t{BTN_SIDE});
  CHECK_EQ(chord("Mod+MouseForward").mouseButton, uint32_t{BTN_EXTRA});
}

UMBRIEL_TEST(parsesLayoutScrollDragAction) {
  Keybind bind;
  CHECK(umbriel::parseAction("layout-scroll-drag", bind));
  CHECK(bind.action == KeybindAction::LayoutScrollDrag);
}

UMBRIEL_TEST(rejectsBareWheelAndMouseBinds) {
  // An unmodified wheel or button bind would swallow all client input.
  Keybind bind;
  CHECK(!parseChord("WheelUp", bind));
  CHECK(!parseChord("MouseLeft", bind));
}

// parseChord: submaps
UMBRIEL_TEST(parsesSubmapPrefix) {
  const Keybind bind = chord("submap[resize],Mod+h");
  CHECK_EQ(bind.submap, std::string{"resize"});
  CHECK(bind.useMod);
  CHECK_EQ(bind.keysym, uint32_t{XKB_KEY_h});
}

UMBRIEL_TEST(submapCommaIsOptional) { CHECK_EQ(chord("submap[resize]Escape").submap, std::string{"resize"}); }

UMBRIEL_TEST(rejectsMalformedSubmapPrefix) {
  Keybind bind;
  CHECK(!parseChord("submap[resize", bind));   // unterminated
  CHECK(!parseChord("submap[],Escape", bind)); // empty name
  CHECK(!parseChord("submap[resize],", bind)); // nothing after the prefix
  CHECK(!parseChord("submap[resize]", bind));  // nothing after the prefix
}

// parseAction
UMBRIEL_TEST(parsesSimpleActions) {
  Keybind bind;
  CHECK(parseAction("cursor-hide", bind));
  CHECK(bind.action == KeybindAction::CursorHide);

  CHECK(parseAction("cursor-show", bind));
  CHECK(bind.action == KeybindAction::CursorShow);

  CHECK(parseAction("window-close", bind));
  CHECK(bind.action == KeybindAction::WindowClose);

  CHECK(parseAction("window-focus-switch-floating", bind));
  CHECK(bind.action == KeybindAction::WindowFocusSwitchFloating);
  CHECK(!parseAction("window-focus-toggle-floating-tiling", bind));

  CHECK(parseAction("session-quit", bind));
  CHECK(bind.action == KeybindAction::SessionQuit);
}

UMBRIEL_TEST(parsesKeyboardLayoutSetIndex) {
  Keybind bind;
  CHECK(parseAction("keyboard-layout-set 2", bind));
  CHECK(bind.action == KeybindAction::KeyboardLayoutSet);
  const auto* arg = umbriel::payloadIf<umbriel::IndexArg>(bind);
  CHECK(arg != nullptr && arg->index == 2);

  CHECK(parseAction("keyboard-layout-set -1", bind));
  CHECK(!parseAction("keyboard-layout-set", bind));
  CHECK(!parseAction("keyboard-layout-set 0", bind));
  CHECK(!parseAction("keyboard-layout-set us", bind));
  CHECK(!parseAction("keyboard-layout-set 1 2", bind));
}

UMBRIEL_TEST(overviewActionsTakeAnOptionalSpreadMode) {
  Keybind bind;
  CHECK(parseAction("overview-toggle", bind));
  const auto* plain = umbriel::payloadIf<umbriel::OverviewModeArg>(bind);
  CHECK(plain == nullptr || !plain->spread);
  CHECK(parseAction("overview-open spread", bind));
  CHECK(bind.action == KeybindAction::OverviewOpen);
  const auto* spread = umbriel::payloadIf<umbriel::OverviewModeArg>(bind);
  CHECK(spread != nullptr && spread->spread);
  CHECK(!parseAction("overview-close spread", bind));
}

UMBRIEL_TEST(windowSwitcherScopeAndDirectionAreIndependent) {
  Keybind bind;
  CHECK(parseAction("window-switcher-hold reverse workspace", bind));
  const auto* arg = umbriel::payloadIf<umbriel::WindowSwitcherArg>(bind);
  CHECK(arg != nullptr && arg->scope == "workspace" && arg->reverse);
  CHECK(!parseAction("window-switcher-cycle reverse reverse", bind));
  CHECK(!parseAction("window-switcher-cycle output current", bind));
  CHECK(!parseAction("window-switcher-hold unknown", bind));
  CHECK(!parseAction("window-switcher-open reverse", bind));
}

UMBRIEL_TEST(parsesSessionQuitConfirmation) {
  Keybind bind;
  CHECK(parseAction("session-quit", bind));
  CHECK(bind.action == KeybindAction::SessionQuit);
  const auto* plain = umbriel::payloadIf<umbriel::QuitArg>(bind);
  CHECK(plain != nullptr);
  CHECK(plain == nullptr || !plain->skipConfirmation);

  CHECK(parseAction("session-quit skip-confirmation", bind));
  const auto* skip = umbriel::payloadIf<umbriel::QuitArg>(bind);
  CHECK(skip != nullptr);
  CHECK(skip == nullptr || skip->skipConfirmation);

  CHECK(!parseAction("session-quit bogus", bind));
  CHECK(!parseAction("session-quit ''", bind));
}

UMBRIEL_TEST(parsesCommandActions) {
  Keybind bind;
  CHECK(parseAction("spawn foot -e htop", bind));
  CHECK(bind.action == KeybindAction::Spawn);
  const auto* spawn = umbriel::payloadIf<umbriel::SpawnArg>(bind);
  CHECK(spawn != nullptr);
  CHECK_EQ(spawn != nullptr ? spawn->command : std::string{}, std::string{"foot -e htop"});
}

UMBRIEL_TEST(submapNoLongerSharesStorageWithSpawn) {
  // A submap name and a shell command live in separate fields.
  Keybind bind;
  CHECK(parseAction("submap resize", bind));
  CHECK(bind.action == KeybindAction::Submap);
  const auto* submap = umbriel::payloadIf<umbriel::SubmapArg>(bind);
  CHECK(submap != nullptr);
  CHECK_EQ(submap != nullptr ? submap->name : std::string{}, std::string{"resize"});
  CHECK(umbriel::payloadIf<umbriel::SpawnArg>(bind) == nullptr);

  CHECK(!parseAction("submap", bind));
  CHECK(!parseAction("submap ''", bind));
  CHECK(!parseAction("submap invalid]name", bind));

  CHECK(parseAction("spawn resize", bind));
  CHECK(umbriel::payloadIf<umbriel::SubmapArg>(bind) == nullptr);
}

UMBRIEL_TEST(onlyResetPopsASubmap) {
  Keybind bind;
  CHECK(parseAction("submap reset", bind));
  CHECK(umbriel::isSubmapResetBind(bind));
  CHECK(!parseAction("submap disable", bind));
  CHECK(parseAction("submap resize", bind));
  CHECK(!umbriel::isSubmapResetBind(bind));

  // Only a submap bind can be a submap reset, whatever its payload says.
  CHECK(parseAction("spawn reset", bind));
  CHECK(!umbriel::isSubmapResetBind(bind));
}

UMBRIEL_TEST(parsesPrimaryExtentFractions) {
  Keybind bind;
  CHECK(parseAction("window-set-primary-extent 0.5", bind));
  CHECK(bind.action == KeybindAction::WindowSetPrimaryExtent);
  const auto* width = umbriel::payloadIf<umbriel::FractionArg>(bind);
  CHECK(width != nullptr);
  if (width != nullptr) {
    CHECK_NEAR(width->fraction, 0.5, 1e-9);
  }

  CHECK(parseAction("window-set-primary-extent 1.0", bind));
  CHECK(parseAction("window-set-primary-extent 0.1", bind));
  // Scrolling columns may span several viewports; the parser cannot know the layout, so wider values parse and the
  // layout clamps what it realizes.
  CHECK(parseAction("window-set-primary-extent 1.5", bind));
  CHECK(parseAction("window-set-primary-extent 4.0", bind));
}

UMBRIEL_TEST(rejectsOutOfRangePrimaryExtentFractions) {
  Keybind bind;
  CHECK(!parseAction("window-set-primary-extent 0", bind)); // below the 0.1 floor
  CHECK(!parseAction("window-set-primary-extent 0.09", bind));
  CHECK(!parseAction("window-set-primary-extent 4.5", bind)); // above the 4.0 wide ceiling
  CHECK(!parseAction("window-set-primary-extent 10", bind));
  CHECK(!parseAction("window-set-primary-extent -0.5", bind));
  CHECK(!parseAction("window-set-primary-extent abc", bind));
  CHECK(!parseAction("window-set-primary-extent 0.5x", bind)); // trailing garbage
  CHECK(!parseAction("window-set-primary-extent ''", bind));
  CHECK(!parseAction("window-set-primary-extent nan", bind));
}

UMBRIEL_TEST(parsesPrimaryExtentDeltas) {
  const auto fraction = [](const Keybind& bind) {
    const auto* width = umbriel::payloadIf<umbriel::FractionArg>(bind);
    return width != nullptr ? width->fraction : 0.0;
  };

  Keybind bind;
  CHECK(parseAction("window-modify-primary-extent -0.2", bind));
  CHECK(bind.action == KeybindAction::WindowModifyPrimaryExtent);
  CHECK_NEAR(fraction(bind), -0.2, 1e-9);

  CHECK(parseAction("window-modify-primary-extent +0.1", bind)); // explicit plus is allowed
  CHECK_NEAR(fraction(bind), 0.1, 1e-9);

  CHECK(parseAction("window-modify-primary-extent 0.25", bind));
  CHECK_NEAR(fraction(bind), 0.25, 1e-9);
}

UMBRIEL_TEST(rejectsInvalidPrimaryExtentDeltas) {
  Keybind bind;
  CHECK(!parseAction("window-modify-primary-extent 0", bind));    // zero delta is a no-op
  CHECK(!parseAction("window-modify-primary-extent 1.5", bind));  // above the 0.9 cap
  CHECK(!parseAction("window-modify-primary-extent -1.0", bind)); // below -0.9
  CHECK(!parseAction("window-modify-primary-extent abc", bind));
  CHECK(!parseAction("window-modify-primary-extent ''", bind));    // empty arg
  CHECK(!parseAction("window-modify-primary-extent", bind));       // requires an argument
  CHECK(!parseAction("window-modify-primary-extent ++0.1", bind)); // only one leading '+'
  CHECK(!parseAction("window-modify-primary-extent 0.1x", bind));  // trailing garbage
  CHECK(!parseAction("window-modify-primary-extent nan", bind));
}

UMBRIEL_TEST(parsesSecondaryExtentActions) {
  Keybind bind;
  CHECK(parseAction("window-set-secondary-extent 0.5", bind));
  CHECK(bind.action == KeybindAction::WindowSetSecondaryExtent);
  const auto* height = umbriel::payloadIf<umbriel::FractionArg>(bind);
  CHECK(height != nullptr);
  if (height != nullptr) {
    CHECK_NEAR(height->fraction, 0.5, 1e-9);
  }

  CHECK(parseAction("window-modify-secondary-extent -0.2", bind));
  CHECK(bind.action == KeybindAction::WindowModifySecondaryExtent);
  height = umbriel::payloadIf<umbriel::FractionArg>(bind);
  CHECK(height != nullptr);
  if (height != nullptr) {
    CHECK_NEAR(height->fraction, -0.2, 1e-9);
  }

  CHECK(parseAction("window-modify-secondary-extent +0.1", bind));
  height = umbriel::payloadIf<umbriel::FractionArg>(bind);
  CHECK(height != nullptr);
  if (height != nullptr) {
    CHECK_NEAR(height->fraction, 0.1, 1e-9);
  }

  CHECK(!parseAction("window-set-secondary-extent 0.05", bind));
  CHECK(!parseAction("window-modify-secondary-extent 0", bind));
}

UMBRIEL_TEST(rejectsRemovedWidthAndHeightActions) {
  constexpr std::array<std::string_view, 8> removed{
      "window-cycle-width",   "window-cycle-width-back", "window-cycle-height",     "window-cycle-height-back",
      "window-set-width 0.5", "window-set-height 0.5",   "window-modify-width 0.1", "window-modify-height 0.1",
  };
  for (const std::string_view action : removed) {
    Keybind bind;
    CHECK(!parseAction(action, bind));
  }
}

UMBRIEL_TEST(parsesLayoutModeActions) {
  Keybind bind;
  CHECK(parseAction("workspace-set-layout scrolling", bind));
  CHECK(bind.action == KeybindAction::WorkspaceSetLayout);
  const auto* scrolling = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(scrolling != nullptr);
  CHECK(scrolling != nullptr && scrolling->mode == umbriel::LayoutMode::Scrolling);

  CHECK(parseAction("workspace-set-layout dwindle", bind));
  const auto* dwindle = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(dwindle != nullptr && dwindle->mode == umbriel::LayoutMode::Dwindle);

  CHECK(parseAction("workspace-set-layout master", bind));
  const auto* master = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(master != nullptr && master->mode == umbriel::LayoutMode::Master);

  CHECK(parseAction("workspace-set-layout toggle", bind));
  const auto* toggle = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(toggle != nullptr && !toggle->mode.has_value());
  CHECK(toggle != nullptr && toggle->toggleSequence.empty());

  CHECK(parseAction("workspace-set-layout toggle scrolling master", bind));
  const auto* twoMode = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(twoMode != nullptr && !twoMode->mode.has_value());
  CHECK(twoMode != nullptr && twoMode->toggleSequence.size() == 2);
  CHECK(twoMode != nullptr && twoMode->toggleSequence[0] == umbriel::LayoutMode::Scrolling);
  CHECK(twoMode != nullptr && twoMode->toggleSequence[1] == umbriel::LayoutMode::Master);

  CHECK(parseAction("workspace-set-layout toggle master scrolling dwindle", bind));
  const auto* threeMode = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(threeMode != nullptr && threeMode->toggleSequence.size() == 3);
  CHECK(threeMode != nullptr && threeMode->toggleSequence[0] == umbriel::LayoutMode::Master);
  CHECK(threeMode != nullptr && threeMode->toggleSequence[1] == umbriel::LayoutMode::Scrolling);
  CHECK(threeMode != nullptr && threeMode->toggleSequence[2] == umbriel::LayoutMode::Dwindle);
}

UMBRIEL_TEST(rejectsInvalidTemporaryArrangementLayouts) {
  Keybind bind;
  CHECK(!parseAction("workspace-arrange", bind));
  CHECK(!parseAction("workspace-arrange stacking", bind));
  CHECK(!parseAction("workspace-arrange spiral", bind));
  CHECK(!parseAction("workspace-arrange Master", bind));
  CHECK(!parseAction("workspace-arrange master dwindle", bind));
}

UMBRIEL_TEST(rejectsInvalidLayoutModeActions) {
  Keybind bind;
  CHECK(!parseAction("workspace-set-layout spiral", bind));                       // not a known mode
  CHECK(!parseAction("workspace-set-layout ''", bind));                           // empty arg
  CHECK(!parseAction("workspace-set-layout", bind));                              // requires an argument
  CHECK(!parseAction("workspace-set-layout Scrolling", bind));                    // exact lowercase only
  CHECK(!parseAction("workspace-set-layout toggle ''", bind));                    // empty mode in sequence
  CHECK(!parseAction("workspace-set-layout toggle scrolling", bind));             // single mode not enough
  CHECK(!parseAction("workspace-set-layout toggle scrolling master ''", bind));   // trailing empty mode
  CHECK(!parseAction("workspace-set-layout toggle scrolling,master", bind));      // commas do not separate modes
  CHECK(!parseAction("workspace-set-layout toggle scrolling spiral", bind));      // unknown in sequence
  CHECK(!parseAction("workspace-set-layout toggle scrolling scrolling", bind));   // repeated mode
  CHECK(!parseAction("workspace-set-layout toggle master dwindle master", bind)); // repeated mode
  CHECK(!parseAction("workspace-set-layout master dwindle", bind));               // extra positional
}

UMBRIEL_TEST(parsesArgumentFreeNewActions) {
  Keybind bind;
  CHECK(parseAction("workspace-next", bind));
  CHECK(bind.action == KeybindAction::WorkspaceNext);
  CHECK(std::holds_alternative<std::monostate>(bind.payload));

  CHECK(parseAction("workspace-previous", bind));
  CHECK(bind.action == KeybindAction::WorkspacePrevious);

  CHECK(parseAction("window-move-to-workspace-next", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspaceNext);

  CHECK(parseAction("window-move-to-workspace-previous", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspacePrevious);

  CHECK(parseAction("window-move-to-workspace-silent-next", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspaceSilentNext);

  CHECK(parseAction("window-move-to-workspace-silent-previous", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspaceSilentPrevious);

  CHECK(parseAction("column-move-to-workspace-next", bind));
  CHECK(bind.action == KeybindAction::ColumnMoveToWorkspaceNext);

  CHECK(parseAction("column-move-to-workspace-previous", bind));
  CHECK(bind.action == KeybindAction::ColumnMoveToWorkspacePrevious);

  CHECK(parseAction("output-focus-left", bind));
  CHECK(bind.action == KeybindAction::OutputFocusLeft);
  CHECK(parseAction("output-focus-right", bind));
  CHECK(bind.action == KeybindAction::OutputFocusRight);

  CHECK(parseAction("window-center", bind));
  CHECK(bind.action == KeybindAction::WindowCenter);

  CHECK(parseAction("window-toggle-maximize-to-edges", bind));
  CHECK(bind.action == KeybindAction::ToggleMaximizeToEdges);
  CHECK(parseAction("column-focus-first", bind));
  CHECK(bind.action == KeybindAction::ColumnFocusFirst);
  CHECK(parseAction("column-focus-last", bind));
  CHECK(bind.action == KeybindAction::ColumnFocusLast);

  CHECK(parseAction("column-move-to-first", bind));
  CHECK(bind.action == KeybindAction::ColumnMoveToFirst);
  CHECK(parseAction("column-move-to-last", bind));
  CHECK(bind.action == KeybindAction::ColumnMoveToLast);

  CHECK(parseAction("window-focus-previous", bind));
  CHECK(bind.action == KeybindAction::WindowFocusPrevious);
  CHECK(parseAction("window-swap-next", bind));
  CHECK(bind.action == KeybindAction::WindowSwapNext);
  CHECK(parseAction("window-swap-previous", bind));
  CHECK(bind.action == KeybindAction::WindowSwapPrevious);
  CHECK(parseAction("layout-master-count-increase", bind));
  CHECK(bind.action == KeybindAction::LayoutMasterCountIncrease);
  CHECK(parseAction("layout-master-count-decrease", bind));
  CHECK(bind.action == KeybindAction::LayoutMasterCountDecrease);
  CHECK(!parseAction("master-count-increase", bind)); // unknown name

  CHECK(parseAction("window-focus-last", bind));
  CHECK(bind.action == KeybindAction::WindowFocusLast);
  CHECK(parseAction("window-consume-left", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeLeft);
  CHECK(parseAction("window-consume-or-expel-left", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeOrExpelLeft);
  CHECK(parseAction("window-consume-right", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeRight);
  CHECK(parseAction("window-consume-or-expel-right", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeOrExpelRight);
  CHECK(parseAction("window-consume-from-left", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeFromLeft);
  CHECK(parseAction("window-consume-from-right", bind));
  CHECK(bind.action == KeybindAction::WindowConsumeFromRight);
  CHECK(!parseAction("window-consume-or-expel", bind));
  CHECK(!parseAction("window-expel-right", bind));
  CHECK(!parseAction("window-consume-from", bind));

  // Argument-free actions reject arguments.
  CHECK(!parseAction("workspace-next 1", bind));
  CHECK(!parseAction("window-move-to-workspace-next 1", bind));
  CHECK(!parseAction("window-move-to-workspace-previous 1", bind));
  CHECK(!parseAction("column-move-to-workspace-next 1", bind));
  CHECK(!parseAction("column-move-to-workspace-previous 1", bind));
  CHECK(!parseAction("output-focus-left DP-1", bind));
  CHECK(!parseAction("window-center x", bind));
  CHECK(!parseAction("window-toggle-maximize-to-edges x", bind));
  CHECK(!parseAction("window-focus-last x", bind));
  CHECK(!parseAction("window-consume-left x", bind));
  CHECK(!parseAction("window-consume-or-expel-left x", bind));
  CHECK(!parseAction("window-consume-right x", bind));
  CHECK(!parseAction("window-consume-or-expel-right x", bind));
  CHECK(!parseAction("window-consume-from-left x", bind));
  CHECK(!parseAction("window-consume-from-right x", bind));
}

UMBRIEL_TEST(parsesWorkspaceSelectors) {
  const auto selector = [](const Keybind& bind) { return umbriel::payloadIf<umbriel::WorkspaceArg>(bind); };

  Keybind bind;
  // Bare positional is always a global workspace name (even all digits).
  CHECK(parseAction("workspace-switch 3", bind));
  CHECK(bind.action == KeybindAction::WorkspaceSwitch);
  const auto* named = selector(bind);
  CHECK(named != nullptr);
  const auto* nameValue = named != nullptr ? std::get_if<umbriel::WorkspaceName>(&named->reference) : nullptr;
  CHECK(nameValue != nullptr && nameValue->value == "3");
  CHECK(named != nullptr && named->output.empty() && !named->create && !named->pull);

  CHECK(parseAction("workspace-switch 4 --create --pull", bind));
  named = selector(bind);
  nameValue = named != nullptr ? std::get_if<umbriel::WorkspaceName>(&named->reference) : nullptr;
  CHECK(nameValue != nullptr && nameValue->value == "4");
  CHECK(named != nullptr && named->create && named->pull);

  CHECK(parseAction("workspace-switch --index 3", bind));
  const auto* position = selector(bind);
  const auto* positionValue =
      position != nullptr ? std::get_if<umbriel::WorkspaceIndex>(&position->reference) : nullptr;
  CHECK(positionValue != nullptr && positionValue->value == 3);
  CHECK(position != nullptr && position->output.empty());

  CHECK(parseAction("window-move-to-workspace --index 2 --output HDMI-A-1", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspace);
  position = selector(bind);
  positionValue = position != nullptr ? std::get_if<umbriel::WorkspaceIndex>(&position->reference) : nullptr;
  CHECK(positionValue != nullptr && positionValue->value == 2);
  CHECK(position != nullptr && position->output == "HDMI-A-1");

  CHECK(parseAction("window-move-to-workspace-silent --output HDMI-A-1 --index 2", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToWorkspaceSilent);
  position = selector(bind);
  positionValue = position != nullptr ? std::get_if<umbriel::WorkspaceIndex>(&position->reference) : nullptr;
  CHECK(positionValue != nullptr && positionValue->value == 2);
  CHECK(position != nullptr && position->output == "HDMI-A-1");

  CHECK(parseAction("column-move-to-workspace 2 --create", bind));
  CHECK(bind.action == KeybindAction::ColumnMoveToWorkspace);
  named = selector(bind);
  nameValue = named != nullptr ? std::get_if<umbriel::WorkspaceName>(&named->reference) : nullptr;
  CHECK(nameValue != nullptr && nameValue->value == "2");
  CHECK(named != nullptr && named->create);

  CHECK(parseAction("workspace-switch 'My web'", bind));
  named = selector(bind);
  nameValue = named != nullptr ? std::get_if<umbriel::WorkspaceName>(&named->reference) : nullptr;
  CHECK(nameValue != nullptr && nameValue->value == "My web");

  CHECK(parseAction("workspace-return-home", bind));
  CHECK(bind.action == KeybindAction::WorkspaceReturnHome);
  const auto* ret = umbriel::payloadIf<umbriel::WorkspaceReturnHomeArg>(bind);
  CHECK(ret != nullptr && !ret->all && !ret->workspace.has_value());

  CHECK(parseAction("workspace-return-home --all", bind));
  ret = umbriel::payloadIf<umbriel::WorkspaceReturnHomeArg>(bind);
  CHECK(ret != nullptr && ret->all && !ret->workspace.has_value());

  CHECK(parseAction("workspace-return-home gaming", bind));
  ret = umbriel::payloadIf<umbriel::WorkspaceReturnHomeArg>(bind);
  CHECK(ret != nullptr && !ret->all && ret->workspace.has_value());
}

UMBRIEL_TEST(rejectsMalformedWorkspaceSelectors) {
  Keybind bind;
  CHECK(!parseAction("workspace-switch ''", bind));                              // empty selector
  CHECK(!parseAction("workspace-switch --output DP-1", bind));                   // no selector
  CHECK(!parseAction("workspace-switch web --output DP-1", bind));               // --output only valid with --index
  CHECK(!parseAction("workspace-switch --index 2 --output", bind));              // flag without value
  CHECK(!parseAction("workspace-switch --index 2 --output ''", bind));           // empty output
  CHECK(!parseAction("workspace-switch a b", bind));                             // two positionals
  CHECK(!parseAction("workspace-switch --index 0", bind));                       // out of range
  CHECK(!parseAction("workspace-switch --index 65", bind));                      // out of range
  CHECK(!parseAction("workspace-switch --index 2 --create", bind));              // --create only for names
  CHECK(!parseAction("workspace-switch --index 2 --pull", bind));                // --pull only for names
  CHECK(!parseAction("workspace-switch \"2", bind));                             // unterminated quote
  CHECK(!parseAction("workspace-switch web --index 2", bind));                   // both positional and --index
  CHECK(!parseAction("workspace-switch --index 2 --output A --output B", bind)); // repeated flag
  CHECK(!parseAction("workspace-switch web --window x", bind));                  // flag not allowed here
  CHECK(!parseAction("workspace-switch web --bogus x", bind));                   // unknown flag
  CHECK(!parseAction("workspace-return-home gaming --all", bind));               // --all with selector
  CHECK(!parseAction("column-move-to-workspace ''", bind));
  CHECK(!parseAction("column-move-to-workspace --output DP-1", bind));
  CHECK(!parseAction("workspace-switch:2", bind));
}

UMBRIEL_TEST(parsesOptionalOutputActions) {
  const auto outputOf = [](const Keybind& bind) {
    const auto* arg = umbriel::payloadIf<umbriel::OutputArg>(bind);
    return arg != nullptr ? arg->output : std::string{};
  };

  Keybind bind;
  CHECK(parseAction("dpms-off", bind));
  CHECK(bind.action == KeybindAction::DpmsOff);
  CHECK(outputOf(bind).empty());
  CHECK(parseAction("dpms-off DP-1", bind));
  CHECK_EQ(outputOf(bind), std::string{"DP-1"});
  CHECK(parseAction("dpms-on", bind));
  CHECK(bind.action == KeybindAction::DpmsOn);
  CHECK(parseAction("dpms-on eDP-1", bind));
  CHECK_EQ(outputOf(bind), std::string{"eDP-1"});

  CHECK(parseAction("screencast-set-output", bind));
  CHECK(bind.action == KeybindAction::ScreenCastSetOutput);
  CHECK(outputOf(bind).empty());
  CHECK(parseAction("screencast-set-output DP-1", bind));
  CHECK_EQ(outputOf(bind), std::string{"DP-1"});

  CHECK(parseAction("output-disable eDP-1", bind));
  CHECK(bind.action == KeybindAction::OutputDisable);
  CHECK_EQ(outputOf(bind), std::string{"eDP-1"});
  CHECK(parseAction("output-enable DP-1", bind));
  CHECK(bind.action == KeybindAction::OutputEnable);
  CHECK_EQ(outputOf(bind), std::string{"DP-1"});
  CHECK(parseAction("output-toggle HDMI-A-1", bind));
  CHECK(bind.action == KeybindAction::OutputToggle);
  CHECK_EQ(outputOf(bind), std::string{"HDMI-A-1"});
  CHECK(!parseAction("output-disable", bind));
  CHECK(!parseAction("output-enable ''", bind));
  CHECK(!parseAction("output-toggle", bind));
}

UMBRIEL_TEST(parsesOutputSdrWhiteAction) {
  const auto sdrWhiteOf = [](const Keybind& bind) {
    const auto* arg = umbriel::payloadIf<umbriel::SdrWhiteArg>(bind);
    return arg != nullptr ? arg->nits : -1.0;
  };
  const auto outputOf = [](const Keybind& bind) {
    const auto* arg = umbriel::payloadIf<umbriel::SdrWhiteArg>(bind);
    return arg != nullptr ? arg->output : std::string{};
  };

  Keybind bind;
  CHECK(parseAction("output-sdr-white 203", bind));
  CHECK(bind.action == KeybindAction::OutputSdrWhite);
  CHECK_NEAR(sdrWhiteOf(bind), 203.0, 1e-9);
  CHECK(outputOf(bind).empty());

  CHECK(parseAction("output-sdr-white 120 --output DP-1", bind));
  CHECK_NEAR(sdrWhiteOf(bind), 120.0, 1e-9);
  CHECK_EQ(outputOf(bind), std::string{"DP-1"});

  // The flag may precede the level, and its value is taken verbatim.
  CHECK(parseAction("output-sdr-white --output vendor/panel 120.5", bind));
  CHECK_NEAR(sdrWhiteOf(bind), 120.5, 1e-9);
  CHECK_EQ(outputOf(bind), std::string{"vendor/panel"});

  CHECK(parseAction("output-sdr-white 80", bind));
  CHECK(parseAction("output-sdr-white 1000", bind));
}

UMBRIEL_TEST(rejectsMalformedOutputSdrWhiteArguments) {
  Keybind bind;
  CHECK(!parseAction("output-sdr-white", bind));              // no level
  CHECK(!parseAction("output-sdr-white ''", bind));           // no level
  CHECK(!parseAction("output-sdr-white 200 --output", bind)); // flag without value
  CHECK(!parseAction("output-sdr-white 200 DP-1", bind));     // output must be a flag
  CHECK(!parseAction("output-sdr-white 79", bind));           // below the configured floor
  CHECK(!parseAction("output-sdr-white 1001", bind));         // above the configured ceiling
  CHECK(!parseAction("output-sdr-white abc", bind));
  CHECK(!parseAction("output-sdr-white nan", bind));
  CHECK(!parseAction("output-sdr-white inf", bind));
  CHECK(!parseAction("output-sdr-white -203", bind));
}

UMBRIEL_TEST(parsesOptionalScratchpadActions) {
  const auto scratchpadOf = [](const Keybind& bind) {
    const auto* arg = umbriel::payloadIf<umbriel::ScratchpadArg>(bind);
    return arg != nullptr ? arg->name : std::string{};
  };

  Keybind bind;
  CHECK(parseAction("scratchpad-toggle", bind));
  CHECK(bind.action == KeybindAction::ScratchpadToggle);
  // The alternative is present even with no name, so the payload still says
  // which action shape it belongs to.
  CHECK(umbriel::payloadIf<umbriel::ScratchpadArg>(bind) != nullptr);
  CHECK(umbriel::payloadIf<umbriel::OutputArg>(bind) == nullptr);
  CHECK(scratchpadOf(bind).empty());

  CHECK(parseAction("scratchpad-toggle terminal", bind));
  CHECK_EQ(scratchpadOf(bind), std::string{"terminal"});

  CHECK(parseAction("window-move-to-scratchpad notes", bind));
  CHECK(bind.action == KeybindAction::WindowMoveToScratchpad);
  CHECK_EQ(scratchpadOf(bind), std::string{"notes"});
  CHECK(parseAction("window-restore-from-scratchpad music", bind));
  CHECK_EQ(scratchpadOf(bind), std::string{"music"});
  CHECK(parseAction("window-toggle-scratchpad chat", bind));
  CHECK(bind.action == KeybindAction::WindowToggleScratchpad);
  CHECK_EQ(scratchpadOf(bind), std::string{"chat"});
  CHECK(parseAction("scratchpad-focus-next terminal", bind));
  CHECK_EQ(scratchpadOf(bind), std::string{"terminal"});

  CHECK(parseAction("window-move-to-scratchpad", bind));
  CHECK(scratchpadOf(bind).empty());
  CHECK(!parseAction("scratchpad-toggle ''", bind));
}

UMBRIEL_TEST(parsesWindowIdActions) {
  Keybind bind;
  CHECK(parseAction("screencast-clear", bind));
  CHECK(bind.action == KeybindAction::ScreenCastClear);
  CHECK(parseAction("screencast-follow-window", bind));
  CHECK(bind.action == KeybindAction::ScreenCastFollowWindow);
  CHECK(parseAction("screencast-follow-output", bind));
  CHECK(bind.action == KeybindAction::ScreenCastFollowOutput);
  CHECK(parseAction("screencast-follow-stop", bind));
  CHECK(bind.action == KeybindAction::ScreenCastFollowStop);
  CHECK(parseAction("screencast-set-window", bind));
  CHECK(bind.action == KeybindAction::ScreenCastSetWindow);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{});
  CHECK(parseAction("screencast-set-window abc123", bind));
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"abc123"});
  CHECK(!parseAction("dynamic-cast-window", bind));
  CHECK(!parseAction("dynamic-cast-output", bind));
  CHECK(!parseAction("dynamic-cast-clear", bind));
  CHECK(parseAction("window-close", bind));
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{});
  CHECK(parseAction("window-close abc123", bind));
  CHECK(bind.action == KeybindAction::WindowClose);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"abc123"});
  CHECK(parseAction("window-kill", bind));
  CHECK(bind.action == KeybindAction::WindowKill);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{});
  CHECK(parseAction("window-kill abc123", bind));
  CHECK(bind.action == KeybindAction::WindowKill);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"abc123"});
  CHECK(!parseAction("window-kill ''", bind));
  CHECK(parseAction("window-focus abc123", bind));
  CHECK(bind.action == KeybindAction::WindowFocusId);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"abc123"});
  CHECK(parseAction("window-focus-warp abc123", bind));
  CHECK(bind.action == KeybindAction::WindowFocusWarpId);
  CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"abc123"});
}

UMBRIEL_TEST(screenshotPipeTakesOneCommandAndOnlyOutputTakesATarget) {
  Keybind bind;
  CHECK(parseAction("screenshot-output --pipe 'cat -' 'Vendor Model Serial'", bind));
  const auto* arg = umbriel::payloadIf<umbriel::ScreenshotArg>(bind);
  CHECK(arg != nullptr);
  CHECK_EQ(arg->output, std::string("Vendor Model Serial"));
  CHECK_EQ(arg->pipe, std::string("cat -"));
  CHECK(parseAction("screenshot-region --pipe cat", bind));
  CHECK(bind.action == KeybindAction::ScreenshotRegion);
  CHECK(!parseAction("screenshot-region DP-1", bind));
  CHECK(!parseAction("screenshot-output DP-1 DP-2", bind));
  CHECK(!parseAction("screenshot-all DP-1", bind));
  CHECK(!parseAction("screenshot-window --pipe", bind));
  CHECK(!parseAction("screenshot-all --pipe '   '", bind));
  CHECK(!parseAction("screenshot-window --pipe cat --pipe cat", bind));
}

UMBRIEL_TEST(screenshotOptionsKeepOnlyWhatWasGiven) {
  using umbriel::ScreenshotOption;
  Keybind bind;
  CHECK(parseAction("screenshot-region --annotate --no-copy-to-clipboard --directory '~/My shots' --quality 80", bind));
  const auto* arg = umbriel::payloadIf<umbriel::ScreenshotArg>(bind);
  CHECK(arg != nullptr);
  CHECK(arg->enabled(ScreenshotOption::Annotate, false));
  CHECK(!arg->enabled(ScreenshotOption::CopyToClipboard, true));
  // An option left out follows the setting, whichever way that is.
  CHECK(arg->enabled(ScreenshotOption::SaveToFile, true));
  CHECK(!arg->enabled(ScreenshotOption::SaveToFile, false));
  CHECK_EQ(
      umbriel::screenshotArgText(*arg),
      std::string(" --annotate --no-copy-to-clipboard --directory '~/My shots' --quality 80")
  );

  CHECK(parseAction("screenshot-output --pick --no-freeze-screen", bind));
  for (const std::string_view invalid :
       {"screenshot-output DP-1 --pick", "screenshot-region --pick", "screenshot-output --pick --pick",
        "screenshot-output --freeze-screen", "screenshot-all --confirm-region", "screenshot-all --unknown",
        "screenshot-all --annotate --no-annotate", "screenshot-all --format", "screenshot-all --format bmp",
        "screenshot-all --no-format", "screenshot-all --quality 0", "screenshot-all --quality 101",
        "screenshot-all --quality 8x", "screenshot-all --directory ' '", "screenshot-all --pipe cat --annotate"}) {
    CHECK(!parseAction(invalid, bind));
  }
  CHECK(parseAction("screenshot-region --pipe cat --no-confirm-region --freeze-screen", bind));
}

UMBRIEL_TEST(screenshotOptionTableFollowsItsEnum) {
  // Options index the table by their enum value.
  const auto specs = umbriel::screenshotOptionSpecs();
  for (size_t i = 0; i < specs.size(); ++i) {
    CHECK_EQ(static_cast<size_t>(specs[i].option), i);
  }
}

UMBRIEL_TEST(payloadAlternativeMatchesTheDeclaredArgKind) {
  // The whole point of the variant: the spec's argKind and the payload the
  // parser produces cannot drift apart.
  for (const auto& spec : umbriel::actionSpecs()) {
    Keybind bind;
    std::string input(spec.name);
    switch (spec.argKind) {
    case ActionArgKind::None:
    case ActionArgKind::Screenshot:
    case ActionArgKind::ScreenshotOutput:
    case ActionArgKind::OptionalOutput:
    case ActionArgKind::OptionalScratchpad:
    case ActionArgKind::OptionalWindowId:
    case ActionArgKind::SkipConfirmation:
    case ActionArgKind::OverviewMode:
    case ActionArgKind::WindowSwitcher:
      break;
    case ActionArgKind::Command:
      input += " value";
      break;
    case ActionArgKind::Submap:
      input += " resize";
      break;
    case ActionArgKind::Fraction:
      input += " 0.5";
      break;
    case ActionArgKind::FractionDelta:
      input += " 0.1";
      break;
    case ActionArgKind::LayoutMode:
      input += " toggle";
      break;
    case ActionArgKind::ArrangeLayout:
      input += " master";
      break;
    case ActionArgKind::WindowRegion:
      input += " left";
      break;
    case ActionArgKind::ColumnDisplay:
      input += " tabbed";
      break;
    case ActionArgKind::Index:
      input += " 2";
      break;
    case ActionArgKind::WorkspaceMoveToOutput:
      input += " current --index 1 --output DP-1";
      break;
    case ActionArgKind::Workspace:
    case ActionArgKind::WorkspaceSwitch:
    case ActionArgKind::WorkspaceDestination:
      input += " web";
      break;
    case ActionArgKind::WorkspaceReturnHome:
      input += " --all";
      break;
    case ActionArgKind::WindowEffectSet:
    case ActionArgKind::WindowEffectCycle:
    case ActionArgKind::ScreenEffectSet:
    case ActionArgKind::ScreenEffectCycle:
    case ActionArgKind::CursorEffectSet:
    case ActionArgKind::CursorEffectCycle:
      input += " sample";
      break;
    case ActionArgKind::Output:
      input += " DP-1";
      break;
    case ActionArgKind::SdrWhite:
      input += " 200 --output DP-1";
      break;
    case ActionArgKind::WindowId:
      input += " abc";
      break;
    case ActionArgKind::WindowMoveTo:
      input += " center 1 1";
      break;
    case ActionArgKind::WindowMoveBy:
      input += " 1 1";
      break;
    case ActionArgKind::WindowOpacitySet:
      input += " 0.5";
      break;
    case ActionArgKind::WindowOpacityModify:
      input += " +0.1";
      break;
    }
    CHECK(parseAction(input, bind));

    switch (spec.argKind) {
    case ActionArgKind::None:
      CHECK(std::holds_alternative<std::monostate>(bind.payload));
      break;
    case ActionArgKind::Screenshot:
    case ActionArgKind::ScreenshotOutput:
      CHECK(umbriel::payloadIf<umbriel::ScreenshotArg>(bind) != nullptr);
      break;
    case ActionArgKind::Command:
      CHECK(umbriel::payloadIf<umbriel::SpawnArg>(bind) != nullptr);
      break;
    case ActionArgKind::Submap:
      CHECK(umbriel::payloadIf<umbriel::SubmapArg>(bind) != nullptr);
      break;
    case ActionArgKind::Fraction:
    case ActionArgKind::FractionDelta:
      CHECK(umbriel::payloadIf<umbriel::FractionArg>(bind) != nullptr);
      break;
    case ActionArgKind::LayoutMode:
      CHECK(umbriel::payloadIf<umbriel::LayoutModeArg>(bind) != nullptr);
      break;
    case ActionArgKind::ArrangeLayout:
      CHECK(umbriel::payloadIf<umbriel::ArrangeLayoutArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowRegion:
      CHECK(umbriel::payloadIf<umbriel::WindowRegionArg>(bind) != nullptr);
      break;
    case ActionArgKind::ColumnDisplay:
      CHECK(umbriel::payloadIf<umbriel::ColumnDisplayArg>(bind) != nullptr);
      break;
    case ActionArgKind::Index:
      CHECK(umbriel::payloadIf<umbriel::IndexArg>(bind) != nullptr);
      break;
    case ActionArgKind::WorkspaceMoveToOutput:
      CHECK(umbriel::payloadIf<umbriel::WorkspaceMoveToOutputArg>(bind) != nullptr);
      break;
    case ActionArgKind::Workspace:
    case ActionArgKind::WorkspaceSwitch:
    case ActionArgKind::WorkspaceDestination:
      CHECK(umbriel::payloadIf<umbriel::WorkspaceArg>(bind) != nullptr);
      break;
    case ActionArgKind::WorkspaceReturnHome:
      CHECK(umbriel::payloadIf<umbriel::WorkspaceReturnHomeArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowEffectSet:
    case ActionArgKind::WindowEffectCycle:
      CHECK(umbriel::payloadIf<umbriel::EffectWindowArg>(bind) != nullptr);
      break;
    case ActionArgKind::ScreenEffectSet:
    case ActionArgKind::ScreenEffectCycle:
      CHECK(umbriel::payloadIf<umbriel::EffectScreenArg>(bind) != nullptr);
      break;
    case ActionArgKind::CursorEffectSet:
    case ActionArgKind::CursorEffectCycle:
      CHECK(umbriel::payloadIf<umbriel::EffectCursorArg>(bind) != nullptr);
      break;
    case ActionArgKind::Output:
    case ActionArgKind::OptionalOutput:
      CHECK(umbriel::payloadIf<umbriel::OutputArg>(bind) != nullptr);
      break;
    case ActionArgKind::OptionalScratchpad:
      CHECK(umbriel::payloadIf<umbriel::ScratchpadArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowId:
    case ActionArgKind::OptionalWindowId:
      CHECK(umbriel::payloadIf<umbriel::WindowIdArg>(bind) != nullptr);
      break;
    case ActionArgKind::SkipConfirmation:
      CHECK(umbriel::payloadIf<umbriel::QuitArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowSwitcher:
      CHECK(umbriel::payloadIf<umbriel::WindowSwitcherArg>(bind) != nullptr);
      break;
    case ActionArgKind::OverviewMode:
      CHECK(umbriel::payloadIf<umbriel::OverviewModeArg>(bind) != nullptr);
      break;
    case ActionArgKind::SdrWhite:
      CHECK(umbriel::payloadIf<umbriel::SdrWhiteArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowMoveTo:
      CHECK(umbriel::payloadIf<umbriel::WindowMoveToArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowMoveBy:
      CHECK(umbriel::payloadIf<umbriel::WindowMoveByArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowOpacitySet:
      CHECK(umbriel::payloadIf<umbriel::WindowOpacitySetArg>(bind) != nullptr);
      break;
    case ActionArgKind::WindowOpacityModify:
      CHECK(umbriel::payloadIf<umbriel::WindowOpacityModifyArg>(bind) != nullptr);
      break;
    }
  }
}

UMBRIEL_TEST(rejectsUnknownActions) {
  Keybind bind;
  CHECK(!parseAction("", bind));
  CHECK(!parseAction("not-an-action", bind));
  CHECK(!parseAction("window-clos", bind));                // truncated
  CHECK(!parseAction("window-close-extra", bind));         // superstring
  CHECK(!parseAction("overview-open arg", bind));          // takes no argument
  CHECK(!parseAction("overview-toggle workspaces", bind)); // only `spread` names a mode
  CHECK(!parseAction("window-focus", bind));               // requires an argument
  CHECK(!parseAction("window-focus ''", bind));            // requires a non-empty argument
  CHECK(!parseAction("spawn", bind));                      // requires an argument
  CHECK(!parseAction("spawn   ", bind));                   // requires a non-empty argument
  CHECK(!parseAction("window-close:abc", bind));           // colon form is not an action name
  CHECK(!parseAction("workspace-switch:2", bind));
  CHECK(!parseAction("spawn:kitty", bind));
}

// action spec table
UMBRIEL_TEST(everyActionSpecRoundTripsThroughParseAction) {
  // The registry is duplicated across the enum, this table, and the dispatch
  // switch. At minimum, every advertised name must parse back to its action.
  for (const auto& spec : umbriel::actionSpecs()) {
    Keybind bind;
    std::string input(spec.name);
    switch (spec.argKind) {
    case ActionArgKind::None:
    case ActionArgKind::Screenshot:
    case ActionArgKind::ScreenshotOutput:
    case ActionArgKind::OptionalOutput:
    case ActionArgKind::OptionalScratchpad:
    case ActionArgKind::OptionalWindowId:
    case ActionArgKind::SkipConfirmation:
    case ActionArgKind::OverviewMode:
    case ActionArgKind::WindowSwitcher:
      break;
    case ActionArgKind::Command:
      input += " true";
      break;
    case ActionArgKind::Submap:
      input += " resize";
      break;
    case ActionArgKind::Fraction:
      input += " 0.5";
      break;
    case ActionArgKind::FractionDelta:
      input += " 0.1";
      break;
    case ActionArgKind::LayoutMode:
      input += " toggle";
      break;
    case ActionArgKind::ArrangeLayout:
      input += " master";
      break;
    case ActionArgKind::WindowRegion:
      input += " left";
      break;
    case ActionArgKind::ColumnDisplay:
      input += " tabbed";
      break;
    case ActionArgKind::Index:
      input += " 2";
      break;
    case ActionArgKind::WorkspaceMoveToOutput:
      input += " current --index 1 --output DP-1";
      break;
    case ActionArgKind::Workspace:
    case ActionArgKind::WorkspaceSwitch:
    case ActionArgKind::WorkspaceDestination:
      input += " web";
      break;
    case ActionArgKind::WorkspaceReturnHome:
      input += " --all";
      break;
    case ActionArgKind::WindowEffectSet:
    case ActionArgKind::WindowEffectCycle:
    case ActionArgKind::ScreenEffectSet:
    case ActionArgKind::ScreenEffectCycle:
    case ActionArgKind::CursorEffectSet:
    case ActionArgKind::CursorEffectCycle:
      input += " sample";
      break;
    case ActionArgKind::Output:
      input += " DP-1";
      break;
    case ActionArgKind::SdrWhite:
      input += " 200 --output DP-1";
      break;
    case ActionArgKind::WindowId:
      input += " abc";
      break;
    case ActionArgKind::WindowMoveTo:
      input += " center 1 1";
      break;
    case ActionArgKind::WindowMoveBy:
      input += " 1 1";
      break;
    case ActionArgKind::WindowOpacitySet:
      input += " 0.5";
      break;
    case ActionArgKind::WindowOpacityModify:
      input += " +0.1";
      break;
    }
    if (!parseAction(input, bind)) {
      CHECK(parseAction(input, bind));
      continue;
    }
    CHECK(bind.action == spec.action);
  }
}

UMBRIEL_TEST(actionSpecNamesAreUniqueAndSorted) {
  const auto specs = umbriel::actionSpecs();
  CHECK(!specs.empty());
  CHECK(std::ranges::is_sorted(specs, {}, &umbriel::ActionSpec::name));
  for (size_t i = 1; i < specs.size(); ++i) {
    CHECK(specs[i - 1].name != specs[i].name);
  }
}

UMBRIEL_TEST(everyActionHasASpec) {
  // actions.cpp guards the handler table with a consteval check; this guards the name table, so no action is
  // unbindable and unreachable over IPC.
  std::array<bool, static_cast<size_t>(KeybindAction::Count)> named{};
  for (const auto& spec : umbriel::actionSpecs()) {
    named[static_cast<size_t>(spec.action)] = true;
  }
  // Enumerator 0 is None, which is never bindable. On failure the reported
  // "got" value is the index of the first action that has no name.
  size_t firstUnnamed = named.size();
  for (size_t action = 1; action < named.size(); ++action) {
    if (!named[action]) {
      firstUnnamed = action;
      break;
    }
  }
  CHECK_EQ(firstUnnamed, named.size());
}

UMBRIEL_TEST(parameterizedSpecsDeclareAParam) {
  for (const auto& spec : umbriel::actionSpecs()) {
    if (spec.argKind == ActionArgKind::None) {
      CHECK(spec.param.empty());
    } else {
      CHECK(!spec.param.empty());
    }
  }
}

UMBRIEL_TEST(everySpecHasAOneLineSummary) {
  // `umbriel msg --help` and docs/user/actions.md print these verbatim in a table cell, so a missing, multi-line, or
  // sentence-shaped summary shows up as broken output rather than a prose choice.
  for (const auto& spec : umbriel::actionSpecs()) {
    CHECK(!spec.summary.empty());
    CHECK(spec.summary.size() <= 60);
    CHECK(!spec.summary.ends_with('.'));
    CHECK(!spec.summary.contains('\n'));
    CHECK(!spec.summary.contains('|')); // would break the markdown table cell
    CHECK(!spec.summary.empty() && std::isupper(static_cast<unsigned char>(spec.summary.front())) != 0);
  }
}

// defaults
UMBRIEL_TEST(defaultKeybindsAreUsable) {
  const auto binds = umbriel::defaultKeybinds();
  CHECK(!binds.empty());

  // A bare keystroke always reaches the client, except the dedicated screenshot key.
  CHECK(std::ranges::all_of(binds, [](const Keybind& bind) {
    return bind.useMod
        || bind.modifiers != 0
        || (bind.keysym == XKB_KEY_Print && bind.action == KeybindAction::ScreenshotRegion);
  }));

  // No default may carry an unset action.
  CHECK(std::ranges::none_of(binds, [](const Keybind& bind) { return bind.action == KeybindAction::None; }));
  const auto close =
      std::ranges::find_if(binds, [](const Keybind& bind) { return bind.action == KeybindAction::WindowClose; });
  CHECK(close != binds.end());
  CHECK(close->useMod);
  CHECK_EQ(close->modifiers, uint32_t{0});
  CHECK_EQ(close->keysym, xkb_keysym_to_lower(XKB_KEY_q));
  // Holding close would also close each window that focus moves to.
  CHECK(!close->repeat);

  const auto lock =
      std::ranges::find_if(binds, [](const Keybind& bind) { return bind.action == KeybindAction::SessionLock; });
  CHECK(lock != binds.end());
  CHECK(lock->useMod);
  CHECK_EQ(lock->modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(lock->keysym, uint32_t{XKB_KEY_l});
  CHECK(!lock->repeat);

  // Overview toggle must not key-repeat: holding it would thrash open/close.
  const auto overview =
      std::ranges::find_if(binds, [](const Keybind& bind) { return bind.action == KeybindAction::OverviewToggle; });
  CHECK(overview != binds.end());
  CHECK(!overview->repeat);

  // Pulling a neighbor in is the same gesture as consuming with Ctrl held, one column over.
  const auto pullLeft = std::ranges::find_if(binds, [](const Keybind& bind) {
    return bind.action == KeybindAction::WindowConsumeFromLeft;
  });
  CHECK(pullLeft != binds.end());
  CHECK_EQ(pullLeft->modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(pullLeft->keysym, xkb_keysym_to_lower(XKB_KEY_comma));
  const auto pullRight = std::ranges::find_if(binds, [](const Keybind& bind) {
    return bind.action == KeybindAction::WindowConsumeFromRight;
  });
  CHECK(pullRight != binds.end());
  CHECK_EQ(pullRight->modifiers, uint32_t{WLR_MODIFIER_CTRL});
  CHECK_EQ(pullRight->keysym, xkb_keysym_to_lower(XKB_KEY_period));

  // Workspaces 1-9 are bound on both the number row and the keypad.
  const auto switches =
      std::ranges::count_if(binds, [](const Keybind& bind) { return bind.action == KeybindAction::WorkspaceSwitch; });
  CHECK_EQ(switches, 18);
}

// Every name `umbriel msg --help` and the keybind reader advertise must round-trip through parseAction with an
// argument of the kind its spec declares, and its help text must describe that same argument. The enum, kActionSpecs,
// and parseAction's switch must agree.
UMBRIEL_TEST(everyAdvertisedActionParsesWithItsDeclaredArgument) {
  const auto sampleFor = [](ActionArgKind kind) -> std::string {
    switch (kind) {
    case ActionArgKind::None:
      return {};
    case ActionArgKind::Screenshot:
      return " --pipe 'cat -'";
    case ActionArgKind::ScreenshotOutput:
      return " DP-1 --pipe 'cat -'";
    case ActionArgKind::Command:
      return " true";
    case ActionArgKind::Submap:
      return " resize";
    case ActionArgKind::Fraction:
      return " 0.5";
    case ActionArgKind::WorkspaceMoveToOutput:
      return " current --index 1 --output DP-1";
    case ActionArgKind::Workspace:
    case ActionArgKind::WorkspaceSwitch:
    case ActionArgKind::WorkspaceDestination:
      return " web";
    case ActionArgKind::WorkspaceReturnHome:
      return " --all";
    case ActionArgKind::WindowEffectSet:
    case ActionArgKind::WindowEffectCycle:
    case ActionArgKind::ScreenEffectSet:
    case ActionArgKind::ScreenEffectCycle:
    case ActionArgKind::CursorEffectSet:
    case ActionArgKind::CursorEffectCycle:
      return " sample";
    case ActionArgKind::Output:
      return " DP-1";
    case ActionArgKind::OptionalOutput:
      return " DP-1";
    case ActionArgKind::OptionalScratchpad:
      return " terminal";
    case ActionArgKind::WindowId:
    case ActionArgKind::OptionalWindowId:
      return " window-1";
    case ActionArgKind::FractionDelta:
      return " 0.1";
    case ActionArgKind::LayoutMode:
      return " scrolling";
    case ActionArgKind::ArrangeLayout:
      return " master";
    case ActionArgKind::WindowRegion:
      return " top_left";
    case ActionArgKind::ColumnDisplay:
      return " normal";
    case ActionArgKind::Index:
      return " -1";
    case ActionArgKind::SkipConfirmation:
      return " skip-confirmation";
    case ActionArgKind::OverviewMode:
      return " spread";
    case ActionArgKind::WindowSwitcher:
      return " output reverse";
    case ActionArgKind::SdrWhite:
      return " 200 --output DP-1";
    case ActionArgKind::WindowMoveTo:
      return " center 1 1";
    case ActionArgKind::WindowMoveBy:
      return " 1 1";
    case ActionArgKind::WindowOpacitySet:
      return " 0.5";
    case ActionArgKind::WindowOpacityModify:
      return " +0.1";
    }
    return {};
  };

  const auto paramFor = [](ActionArgKind kind) -> std::string_view {
    switch (kind) {
    case ActionArgKind::None:
      return "";
    case ActionArgKind::Screenshot:
      return "[<options>]";
    case ActionArgKind::ScreenshotOutput:
      return "[<output>] [<options>]";
    case ActionArgKind::Command:
      return "<cmd...>";
    case ActionArgKind::Submap:
      return "<name>";
    case ActionArgKind::Fraction:
      return "<fraction>";
    case ActionArgKind::WorkspaceMoveToOutput:
      return "<destination> [<name> | --index <1-64> [--output <output>]]";
    case ActionArgKind::Workspace:
      return "<name> | --index <1-64> [--output <output>]";
    case ActionArgKind::WorkspaceSwitch:
      return "<name> [--create] [--pull] | --index <1-64> [--output <output>]";
    case ActionArgKind::WorkspaceDestination:
      return "<name> [--create] | --index <1-64> [--output <output>]";
    case ActionArgKind::WorkspaceReturnHome:
      return "[<name> | --index <1-64> [--output <output>] | --all]";
    case ActionArgKind::WindowEffectSet:
      return "<name> [--window <window-id>]";
    case ActionArgKind::WindowEffectCycle:
      return "[<pool>] [--window <window-id>]";
    case ActionArgKind::ScreenEffectSet:
      return "<name> [--output <output>]";
    case ActionArgKind::ScreenEffectCycle:
      return "[<pool>] [--output <output>]";
    case ActionArgKind::CursorEffectSet:
      return "<name>";
    case ActionArgKind::CursorEffectCycle:
      return "[<pool>]";
    case ActionArgKind::Output:
      return "<output>";
    case ActionArgKind::OptionalOutput:
      return "[<output>]";
    case ActionArgKind::OptionalScratchpad:
      return "[<scratchpad>]";
    case ActionArgKind::WindowId:
      return "<window-id>";
    case ActionArgKind::OptionalWindowId:
      return "[<window-id>]";
    case ActionArgKind::FractionDelta:
      return "<delta>";
    case ActionArgKind::LayoutMode:
      return "<scrolling|dwindle|master|stacking|toggle [mode1 mode2 ...]>";
    case ActionArgKind::ArrangeLayout:
      return "<scrolling|dwindle|master>";
    case ActionArgKind::WindowRegion:
      return "<left|right|top|bottom|top_left|top_right|bottom_left|bottom_right>";
    case ActionArgKind::ColumnDisplay:
      return "<normal|tabbed>";
    case ActionArgKind::Index:
      return "<index>";
    case ActionArgKind::SdrWhite:
      return "<nits> [--output <output>]";
    case ActionArgKind::SkipConfirmation:
      return "[skip-confirmation]";
    case ActionArgKind::OverviewMode:
      return "[spread]";
    case ActionArgKind::WindowSwitcher:
      return "[all|output|workspace|current] [reverse]";
    case ActionArgKind::WindowMoveTo:
      return "<anchor> <x> <y> [--window <window-id>]";
    case ActionArgKind::WindowMoveBy:
      return "<delta-x> <delta-y> [--window <window-id>]";
    case ActionArgKind::WindowOpacitySet:
      return "<opacity|reset> [--window <window-id>]";
    case ActionArgKind::WindowOpacityModify:
      return "<delta> [--window <window-id>]";
    }
    return "";
  };

  size_t swept = 0;
  for (const ActionSpec& spec : umbriel::actionSpecs()) {
    Keybind bind;
    const std::string text = std::string(spec.name) + sampleFor(spec.argKind);
    CHECK(parseAction(text, bind));
    CHECK(bind.action == spec.action);
    // An optional argument must also parse without one.
    if (spec.argKind == ActionArgKind::Screenshot
        || spec.argKind == ActionArgKind::ScreenshotOutput
        || spec.argKind == ActionArgKind::OptionalOutput
        || spec.argKind == ActionArgKind::OptionalScratchpad
        || spec.argKind == ActionArgKind::OptionalWindowId
        || spec.argKind == ActionArgKind::SkipConfirmation
        || spec.argKind == ActionArgKind::WindowSwitcher
        || spec.argKind == ActionArgKind::OverviewMode) {
      Keybind bare;
      CHECK(parseAction(spec.name, bare));
      CHECK(bare.action == spec.action);
    }
    // `msg --help` and docs/user/actions.md render `param` verbatim, so it is what the user types against.
    const std::string_view expectedParam = paramFor(spec.argKind);
    CHECK_EQ(std::string(spec.param), std::string(expectedParam));
    ++swept;
  }
  CHECK(swept > 100);
}

UMBRIEL_TEST(effectActionsParseTypedTargets) {
  Keybind bind;
  for (const std::string kind : {"window", "backdrop", "border"}) {
    CHECK(parseAction("effect-" + kind + "-set scanlines --window window-1", bind));
    const auto* selected = umbriel::payloadIf<umbriel::EffectWindowArg>(bind);
    CHECK(selected != nullptr);
    CHECK_EQ(selected->name, std::string{"scanlines"});
    CHECK_EQ(selected->id, std::string{"window-1"});
    CHECK(parseAction("effect-" + kind + "-cycle --window window-1", bind));
    selected = umbriel::payloadIf<umbriel::EffectWindowArg>(bind);
    CHECK(selected->name.empty());
    CHECK_EQ(selected->id, std::string{"window-1"});
    CHECK(parseAction("effect-" + kind + "-cycle", bind));
    CHECK(umbriel::payloadIf<umbriel::EffectWindowArg>(bind)->name.empty());
    CHECK(parseAction("effect-" + kind + "-set off", bind));
    CHECK_EQ(umbriel::payloadIf<umbriel::EffectWindowArg>(bind)->name, std::string{"off"});
    for (const std::string op : {"toggle", "reset"}) {
      CHECK(parseAction(std::format("effect-{}-{} window-1", kind, op), bind));
      CHECK_EQ(umbriel::payloadIf<umbriel::WindowIdArg>(bind)->id, std::string{"window-1"});
      CHECK(parseAction(std::format("effect-{}-{}", kind, op), bind));
    }
  }
  CHECK(parseAction("effect-screen-set cinema --output vendor/panel", bind));
  const auto* screen = umbriel::payloadIf<umbriel::EffectScreenArg>(bind);
  CHECK_EQ(screen->name, std::string{"cinema"});
  CHECK_EQ(screen->output, std::string{"vendor/panel"});
  CHECK(parseAction("effect-screen-cycle --output vendor/panel", bind));
  screen = umbriel::payloadIf<umbriel::EffectScreenArg>(bind);
  CHECK(screen->name.empty());
  CHECK_EQ(screen->output, std::string{"vendor/panel"});
  CHECK(parseAction("effect-screen-toggle vendor/panel", bind));
  CHECK_EQ(umbriel::payloadIf<umbriel::OutputArg>(bind)->output, std::string{"vendor/panel"});
  CHECK(parseAction("effect-screen-reset vendor/panel", bind));
  CHECK_EQ(umbriel::payloadIf<umbriel::OutputArg>(bind)->output, std::string{"vendor/panel"});
  CHECK(parseAction("effect-cursor-set halo", bind));
  CHECK_EQ(umbriel::payloadIf<umbriel::EffectCursorArg>(bind)->name, std::string{"halo"});
  CHECK(parseAction("effect-cursor-cycle", bind));
  CHECK(umbriel::payloadIf<umbriel::EffectCursorArg>(bind)->name.empty());
  CHECK(parseAction("effect-cursor-toggle", bind));
  CHECK(std::holds_alternative<std::monostate>(bind.payload));
  CHECK(parseAction("effect-cursor-reset", bind));
  CHECK(std::holds_alternative<std::monostate>(bind.payload));
}

UMBRIEL_TEST(effectActionsRejectMalformedNamesAndTargets) {
  Keybind bind;
  for (const std::string kind : {"window", "backdrop", "border", "screen", "cursor"}) {
    const std::string flag = kind == "screen" ? "output" : "window";
    for (const std::string& arg :
         std::vector<std::string>{"", " ''", " --" + flag + " target", " name --" + flag, " a b"}) {
      CHECK(!parseAction(std::format("effect-{}-set{}", kind, arg), bind));
    }
    for (const std::string& arg :
         std::vector<std::string>{" ''", " off", " off --" + flag + " target", " name --" + flag, " a b"}) {
      CHECK(!parseAction(std::format("effect-{}-cycle{}", kind, arg), bind));
    }
    CHECK(!parseAction("effect-" + kind + "-toggle ''", bind));
    CHECK(!parseAction("effect-" + kind + "-reset ''", bind));
  }
  for (const std::string op : {"set", "cycle"}) {
    CHECK(!parseAction("effect-cursor-" + op + " name --window target", bind));
    CHECK(!parseAction("effect-cursor-" + op + " name --output target", bind));
  }
  CHECK(!parseAction("effect-window-set name --output target", bind));
  CHECK(!parseAction("effect-screen-set name --window target", bind));
  CHECK(!parseAction("effect-cursor-toggle name", bind));
  CHECK(!parseAction("effect-cursor-reset name", bind));
}

UMBRIEL_TEST(effectActionReferencesDescribeOnlyNamedRoots) {
  Keybind bind;
  for (const auto& [name, kind] : std::array{
           std::pair{"backdrop", umbriel::EffectKind::Backdrop}, std::pair{"window", umbriel::EffectKind::Window},
           std::pair{"border", umbriel::EffectKind::Border}, std::pair{"screen", umbriel::EffectKind::Screen},
           std::pair{"cursor", umbriel::EffectKind::Cursor}
       }) {
    for (const std::string op : {"set", "cycle"}) {
      CHECK(parseAction("effect-" + std::string(name) + "-" + op + " selected", bind));
      const auto reference = umbriel::effectActionReference(bind);
      CHECK(reference.has_value());
      CHECK_EQ(reference->name, std::string_view{"selected"});
      CHECK(reference->kind == kind);
      CHECK(reference->poolRequired == (op == "cycle"));
    }
    for (const std::string suffix : {"set off", "cycle", "toggle", "reset"}) {
      CHECK(parseAction("effect-" + std::string(name) + "-" + suffix, bind));
      CHECK(!umbriel::effectActionReference(bind));
    }
  }
  CHECK(parseAction("spawn hello", bind));
  CHECK(!umbriel::effectActionReference(bind));
}

UMBRIEL_TEST(windowMoveToActionParseArgs) {
  using umbriel::WindowMoveToArg;
  using umbriel::WindowPositionAnchor;
  Keybind bind;
  for (const auto& [name, anchor] : umbriel::kWindowPositionAnchorNames) {
    CHECK(parseAction("window-move-to " + std::string(name) + " 10 20 --window abc", bind));
    const auto* arg = umbriel::payloadIf<WindowMoveToArg>(bind);
    CHECK((arg != nullptr && *arg == WindowMoveToArg{.id = "abc", .position = {.x = 10, .y = 20, .anchor = anchor}}));
  }
  const auto parsed = [&](std::string_view input) {
    const auto* arg = parseAction(input, bind) ? umbriel::payloadIf<WindowMoveToArg>(bind) : nullptr;
    return arg != nullptr ? std::optional(*arg) : std::nullopt;
  };
  CHECK(
      (parsed("window-move-to center 10 20")
       == WindowMoveToArg{.id = "", .position = {.x = 10, .y = 20, .anchor = WindowPositionAnchor::Center}})
  );
  CHECK(
      (parsed("window-move-to right +10 +20")
       == WindowMoveToArg{.id = "", .position = {.x = 10, .y = 20, .anchor = WindowPositionAnchor::Right}})
  );
  CHECK(
      (parsed("window-move-to bottom -10 -20")
       == WindowMoveToArg{.id = "", .position = {.x = -10, .y = -20, .anchor = WindowPositionAnchor::Bottom}})
  );
}

UMBRIEL_TEST(windowMoveToActionRejectMalformedArgs) {
  Keybind bind;
  CHECK(!parseAction("window-move-to", bind));
  CHECK(!parseAction("window-move-to bottom_left", bind));
  CHECK(!parseAction("window-move-to anchor 0 0", bind));
  CHECK(!parseAction("window-move-to center/0/0", bind));
  CHECK(!parseAction("window-move-to center '' ''", bind));
  CHECK(!parseAction("window-move-to center 0", bind));
  CHECK(!parseAction("window-move-to center a 10", bind));
  CHECK(!parseAction("window-move-to center 10 a", bind));
  CHECK(!parseAction("window-move-to top_left 0 0 0", bind));
  CHECK(!parseAction("window-move-to top_left 3.9 0", bind));
  CHECK(!parseAction("window-move-to top_left 0 3.9", bind));
  CHECK(!parseAction("window-move-to center 10 10 --window", bind));
  CHECK(!parseAction("window-move-to center 10 10 --output DP-1", bind));
}

UMBRIEL_TEST(windowMoveByActionParseArgs) {
  using umbriel::WindowMoveByArg;
  Keybind bind;
  const auto parsed = [&](std::string_view input) {
    const auto* arg = parseAction(input, bind) ? umbriel::payloadIf<WindowMoveByArg>(bind) : nullptr;
    return arg != nullptr ? std::optional(*arg) : std::nullopt;
  };
  CHECK((parsed("window-move-by 10 20") == WindowMoveByArg{.id = "", .deltaX = 10, .deltaY = 20}));
  CHECK((parsed("window-move-by 10 20 --window abc") == WindowMoveByArg{.id = "abc", .deltaX = 10, .deltaY = 20}));
  CHECK((parsed("window-move-by --window abc 10 20") == WindowMoveByArg{.id = "abc", .deltaX = 10, .deltaY = 20}));
  CHECK((parsed("window-move-by +10 +20") == WindowMoveByArg{.id = "", .deltaX = 10, .deltaY = 20}));
  CHECK((parsed("window-move-by -10 20") == WindowMoveByArg{.id = "", .deltaX = -10, .deltaY = 20}));
  CHECK((parsed("window-move-by 10 -20") == WindowMoveByArg{.id = "", .deltaX = 10, .deltaY = -20}));
}

UMBRIEL_TEST(windowMoveByActionRejectMalformedArgs) {
  Keybind bind;
  CHECK(!parseAction("window-move-by", bind));
  CHECK(!parseAction("window-move-by 10", bind));
  CHECK(!parseAction("window-move-by 10/20", bind));
  CHECK(!parseAction("window-move-by '' ''", bind));
  CHECK(!parseAction("window-move-by abc", bind));
  CHECK(!parseAction("window-move-by abc 0", bind));
  CHECK(!parseAction("window-move-by 0 abc", bind));
  CHECK(!parseAction("window-move-by 3.4 0", bind));
  CHECK(!parseAction("window-move-by 0 3.4", bind));
  CHECK(!parseAction("window-move-by 0 0 abc", bind));
  CHECK(!parseAction("window-move-by 10 10 --window", bind));
}

UMBRIEL_TEST(parsesStackingLayoutAndCustomCycle) {
  Keybind bind;
  CHECK(parseAction("workspace-set-layout stacking", bind));
  const auto* arg = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(arg != nullptr && arg->mode == umbriel::LayoutMode::Stacking);
  CHECK(parseAction("workspace-set-layout toggle stacking scrolling", bind));
  arg = umbriel::payloadIf<umbriel::LayoutModeArg>(bind);
  CHECK(arg != nullptr && !arg->mode.has_value());
  CHECK(arg != nullptr && arg->toggleSequence.size() == 2);
  CHECK(arg != nullptr && arg->toggleSequence[0] == umbriel::LayoutMode::Stacking);
  CHECK(arg != nullptr && arg->toggleSequence[1] == umbriel::LayoutMode::Scrolling);
  CHECK(!parseAction("workspace-set-layout floating", bind));
  CHECK(!parseAction("workspace-set-layout toggle scrolling floating", bind));
  CHECK(parseAction("window-toggle-floating", bind));
  CHECK(parseAction("window-focus-switch-floating", bind));
}

UMBRIEL_TEST(parsesRegionActionsAndRejectsRemovedNames) {
  Keybind bind;
  CHECK(parseAction("window-set-region top_left", bind));
  CHECK(bind.action == KeybindAction::WindowSetRegion);
  const auto* arg = umbriel::payloadIf<umbriel::WindowRegionArg>(bind);
  CHECK(arg != nullptr && arg->region == umbriel::WindowRegion::TopLeft);
  CHECK(parseAction("window-set-region top", bind));
  arg = umbriel::payloadIf<umbriel::WindowRegionArg>(bind);
  CHECK(arg != nullptr && arg->region == umbriel::WindowRegion::Top);
  CHECK(parseAction("window-set-region bottom", bind));
  arg = umbriel::payloadIf<umbriel::WindowRegionArg>(bind);
  CHECK(arg != nullptr && arg->region == umbriel::WindowRegion::Bottom);
  CHECK(parseAction("window-clear-region", bind));
  CHECK(bind.action == KeybindAction::WindowClearRegion);
  CHECK(!parseAction("window-set-region top-left", bind));
  CHECK(!parseAction("window-set-region", bind));
  CHECK(!parseAction("window-clear-region left", bind));
  CHECK(!parseAction("window-snap left", bind));
  CHECK(!parseAction("window-unsnap", bind));
  CHECK(!parseAction("window-toggle-region left", bind));
}

UMBRIEL_TEST(splitsActionStringsLikeAShell) {
  std::vector<std::string> words;
  CHECK(umbriel::splitActionString(R"(a 'b c' "d \"e\"" f\ g)", words));
  CHECK((words == std::vector<std::string>{"a", "b c", "d \"e\"", "f g"}));
  CHECK(umbriel::splitActionString(R"(a"b c" '' "")", words));
  CHECK((words == std::vector<std::string>{"ab c", "", ""}));
  CHECK(!umbriel::splitActionString(R"("x)", words));
  CHECK(words.empty());
  CHECK(!umbriel::splitActionString(R"('workspace-switch' x\)", words));
  CHECK((words == std::vector<std::string>{"workspace-switch"}));
}

UMBRIEL_TEST(spawnKeepsTheRawRestOfAConfigString) {
  Keybind bind;
  CHECK(parseAction(R"x(spawn grim -g "$(slurp)" out.png)x", bind));
  const auto* spawn = umbriel::payloadIf<umbriel::SpawnArg>(bind);
  CHECK_EQ(spawn != nullptr ? spawn->command : std::string{}, std::string{R"x(grim -g "$(slurp)" out.png)x"});
  // Only the separating whitespace is dropped; a trailing escaped space belongs to the command.
  CHECK(parseAction(R"x(spawn printf '%s' foo\ )x", bind));
  spawn = umbriel::payloadIf<umbriel::SpawnArg>(bind);
  CHECK_EQ(spawn != nullptr ? spawn->command : std::string{}, std::string{R"x(printf '%s' foo\ )x"});

  const std::vector<std::string> words{"spawn", "kitty", "-e", "htop"};
  CHECK(umbriel::parseActionWords(words, bind));
  spawn = umbriel::payloadIf<umbriel::SpawnArg>(bind);
  CHECK_EQ(spawn != nullptr ? spawn->command : std::string{}, std::string{"kitty -e htop"});
}

UMBRIEL_TEST(parsesActionWords) {
  Keybind bind;
  CHECK(!umbriel::parseActionWords(std::vector<std::string>{}, bind));
  CHECK(!umbriel::parseActionWords(std::vector<std::string>{"workspace-switch:2"}, bind));
  CHECK(umbriel::parseActionWords(std::vector<std::string>{"workspace-switch", "2"}, bind));
  const auto* selector = umbriel::payloadIf<umbriel::WorkspaceArg>(bind);
  const auto* name = selector != nullptr ? std::get_if<umbriel::WorkspaceName>(&selector->reference) : nullptr;
  CHECK(name != nullptr && name->value == "2");
  // IPC words are not split again.
  CHECK(umbriel::parseActionWords(std::vector<std::string>{"workspace-switch", "My web"}, bind));
  selector = umbriel::payloadIf<umbriel::WorkspaceArg>(bind);
  name = selector != nullptr ? std::get_if<umbriel::WorkspaceName>(&selector->reference) : nullptr;
  CHECK(name != nullptr && name->value == "My web");
  CHECK(!umbriel::parseActionWords(std::vector<std::string>{"window-close", ""}, bind));
}

UMBRIEL_TEST(effectCycleRejectsOffAndLayoutToggleNeedsTwoModes) {
  Keybind bind;
  CHECK(!parseAction("effect-window-cycle off", bind));
  CHECK(!parseAction("workspace-set-layout toggle master", bind));
  CHECK(parseAction("window-move-to top_left -10 20 --window w", bind));
}

UMBRIEL_TEST(workspaceOutputTargetsReuseWorkspaceSelectors) {
  const struct {
    std::string_view input;
    umbriel::WorkspaceMoveToOutputArg expected;
  } cases[] = {
      {"DP-2", {"DP-2", std::nullopt}},
      {"'Vendor Model Serial' 'My web'",
       {"Vendor Model Serial", umbriel::WorkspaceArg{umbriel::WorkspaceName{"My web"}, ""}}},
      {"DP-2 --index 3 --output DP-1", {"DP-2", umbriel::WorkspaceArg{umbriel::WorkspaceIndex{3}, "DP-1"}}},
  };
  for (const auto& [input, expected] : cases) {
    Keybind bind;
    CHECK(parseAction("workspace-move-to-output " + std::string(input), bind));
    const auto* arg = umbriel::payloadIf<umbriel::WorkspaceMoveToOutputArg>(bind);
    CHECK(arg != nullptr && *arg == expected);
  }
  for (const std::string_view input :
       {"workspace-move-to-output", "workspace-move-to-output DP-2 --output DP-1",
        "workspace-move-to-output current WEB OTHER", "workspace-move-to-output current WEB --index 2",
        "workspace-move-to-output current WEB --output DP-1", "workspace-move-to-output current --index 0",
        "workspace-move-to-output current --index 65", "workspace-move-to-output:DP-2/WEB/DP-1",
        "workspace-move-to-output DP-2 --index 2 --output DP-1 --output DP-3"}) {
    Keybind bind;
    CHECK(!parseAction(input, bind));
  }
}

UMBRIEL_TEST(windowSetOpacityActionParseArgs) {
  using umbriel::WindowOpacitySetArg;
  Keybind bind;
  CHECK(parseAction("window-set-opacity 0.0", bind));
  CHECK(bind.action == KeybindAction::WindowSetOpacity);
  const auto* arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id.empty() && arg->opacity.has_value());
  if (arg != nullptr && arg->opacity.has_value()) {
    CHECK_NEAR(*arg->opacity, 0.0, 1e-9);
  }

  CHECK(parseAction("window-set-opacity 0.5", bind));
  arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id.empty() && arg->opacity.has_value());
  if (arg != nullptr && arg->opacity.has_value()) {
    CHECK_NEAR(*arg->opacity, 0.5, 1e-9);
  }

  CHECK(parseAction("window-set-opacity 1.0", bind));
  arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id.empty() && arg->opacity.has_value());
  if (arg != nullptr && arg->opacity.has_value()) {
    CHECK_NEAR(*arg->opacity, 1.0, 1e-9);
  }

  CHECK(parseAction("window-set-opacity reset", bind));
  arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id.empty() && !arg->opacity.has_value());

  CHECK(parseAction("window-set-opacity 0.75 --window abc", bind));
  arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id == "abc" && arg->opacity.has_value());
  if (arg != nullptr && arg->opacity.has_value()) {
    CHECK_NEAR(*arg->opacity, 0.75, 1e-9);
  }

  CHECK(parseAction("window-set-opacity --window xyz reset", bind));
  arg = umbriel::payloadIf<WindowOpacitySetArg>(bind);
  CHECK(arg != nullptr && arg->id == "xyz" && !arg->opacity.has_value());
}

UMBRIEL_TEST(windowSetOpacityActionRejectMalformedArgs) {
  Keybind bind;
  for (const std::string_view input : {
           "window-set-opacity",
           "window-set-opacity ''",
           "window-set-opacity -0.1",
           "window-set-opacity 1.1",
           "window-set-opacity nan",
           "window-set-opacity inf",
           "window-set-opacity -inf",
           "window-set-opacity abc",
           "window-set-opacity 0.5 0.6",
           "window-set-opacity 0.5 --window",
           "window-set-opacity 0.5 --output DP-1",
           "window-set-opacity reset extra",
       }) {
    CHECK(!parseAction(input, bind));
  }
}

UMBRIEL_TEST(windowModifyOpacityActionParseArgs) {
  using umbriel::WindowOpacityModifyArg;
  Keybind bind;
  CHECK(parseAction("window-modify-opacity +0.1", bind));
  CHECK(bind.action == KeybindAction::WindowModifyOpacity);
  const auto* arg = umbriel::payloadIf<WindowOpacityModifyArg>(bind);
  CHECK(arg != nullptr && arg->id.empty());
  if (arg != nullptr) {
    CHECK_NEAR(arg->delta, 0.1, 1e-9);
  }

  CHECK(parseAction("window-modify-opacity -0.2", bind));
  arg = umbriel::payloadIf<WindowOpacityModifyArg>(bind);
  CHECK(arg != nullptr && arg->id.empty());
  if (arg != nullptr) {
    CHECK_NEAR(arg->delta, -0.2, 1e-9);
  }

  CHECK(parseAction("window-modify-opacity 0.5 --window abc", bind));
  arg = umbriel::payloadIf<WindowOpacityModifyArg>(bind);
  CHECK(arg != nullptr && arg->id == "abc");
  if (arg != nullptr) {
    CHECK_NEAR(arg->delta, 0.5, 1e-9);
  }

  CHECK(parseAction("window-modify-opacity -1.0", bind));
  arg = umbriel::payloadIf<WindowOpacityModifyArg>(bind);
  CHECK(arg != nullptr && arg->id.empty());
  if (arg != nullptr) {
    CHECK_NEAR(arg->delta, -1.0, 1e-9);
  }
}

UMBRIEL_TEST(windowModifyOpacityActionRejectMalformedArgs) {
  Keybind bind;
  for (const std::string_view input : {
           "window-modify-opacity",
           "window-modify-opacity ''",
           "window-modify-opacity 0",
           "window-modify-opacity 0.0",
           "window-modify-opacity +0.0",
           "window-modify-opacity -0.0",
           "window-modify-opacity 1.5",
           "window-modify-opacity -1.5",
           "window-modify-opacity nan",
           "window-modify-opacity inf",
           "window-modify-opacity -inf",
           "window-modify-opacity ++0.1",
           "window-modify-opacity +-0.1",
           "window-modify-opacity 0.1 0.2",
           "window-modify-opacity 0.1 --window",
           "window-modify-opacity 0.1 --output DP-1",
       }) {
    CHECK(!parseAction(input, bind));
  }
}

int main() { return RUN_TESTS(); }
