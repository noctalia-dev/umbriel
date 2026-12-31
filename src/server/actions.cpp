#include "server/actions.h"

#include "server/actions/handlers.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <utility>

namespace umbriel {

  namespace {

    // A handler shared by several actions, with what tells this one apart.
    template <auto Handler, auto... Args> bool with(Server& server, const Keybind& bind, std::string* error) {
      return Handler(server, bind, error, Args...);
    }

    struct ActionHandler {
      KeybindAction action;
      ActionHandlerFn run;
    };

    constexpr ActionHandler kActionHandlerList[] = {
        {KeybindAction::Spawn, &actions::spawn},
        {KeybindAction::WindowClose, &actions::closeWindow},
        {KeybindAction::WindowKill, &actions::killWindow},
        {KeybindAction::WindowMinimize, &actions::minimizeWindow},
        {KeybindAction::WindowRestoreMinimized, &actions::restoreMinimized},
        {KeybindAction::WorkspaceToggleShowDesktop, &actions::toggleShowDesktop},
        {KeybindAction::SessionLock, &actions::lockSession},
        {KeybindAction::SessionQuit, &actions::quitSession},
        {KeybindAction::WindowFocusLeft, with<&actions::focusTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowFocusRight, with<&actions::focusTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowFocusOrOutputLeft, with<&actions::focusTowardsOrOutput, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowFocusOrOutputRight, with<&actions::focusTowardsOrOutput, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowFocusUp, with<&actions::focusTowards, WLR_DIRECTION_UP>},
        {KeybindAction::WindowFocusDown, with<&actions::focusTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowFocusOrWorkspaceUp, with<&actions::focusTowardsOrWorkspace, WLR_DIRECTION_UP>},
        {KeybindAction::WindowFocusOrWorkspaceDown, with<&actions::focusTowardsOrWorkspace, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowFocusSwitchFloating, &actions::focusAcrossLayers},
        {KeybindAction::WindowFocusOrOutputUp, with<&actions::focusTowardsOrOutput, WLR_DIRECTION_UP>},
        {KeybindAction::WindowFocusOrOutputDown, with<&actions::focusTowardsOrOutput, WLR_DIRECTION_DOWN>},
        {KeybindAction::ColumnMoveLeft, with<&actions::moveColumn, -1>},
        {KeybindAction::ColumnMoveRight, with<&actions::moveColumn, 1>},
        {KeybindAction::ColumnMoveToWorkspace, &actions::sendColumnToWorkspace},
        {KeybindAction::ColumnMoveToWorkspaceNext, with<&actions::sendColumnToWorkspaceStep, 1>},
        {KeybindAction::ColumnMoveToWorkspacePrevious, with<&actions::sendColumnToWorkspaceStep, -1>},
        {KeybindAction::WindowMoveOrOutputLeft, with<&actions::moveWindowOrOutput, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowMoveOrOutputRight, with<&actions::moveWindowOrOutput, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowMoveUp, with<&actions::moveWindow, WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveDown, with<&actions::moveWindow, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowMoveLeft, with<&actions::moveWindow, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowMoveRight, with<&actions::moveWindow, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowMoveOrWorkspaceUp, with<&actions::moveWindowOrWorkspace, WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveOrWorkspaceDown, with<&actions::moveWindowOrWorkspace, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowMoveOrOutputUp, with<&actions::moveWindowOrOutput, WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveOrOutputDown, with<&actions::moveWindowOrOutput, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowConsumeLeft, with<&actions::consumeWindow, -1>},
        {KeybindAction::WindowConsumeOrExpelLeft, with<&actions::consumeOrExpelWindow, -1>},
        {KeybindAction::WindowConsumeRight, with<&actions::consumeWindow, 1>},
        {KeybindAction::WindowConsumeOrExpelRight, with<&actions::consumeOrExpelWindow, 1>},
        {KeybindAction::WindowConsumeFromLeft, with<&actions::consumeNeighbor, -1>},
        {KeybindAction::WindowConsumeFromRight, with<&actions::consumeNeighbor, 1>},
        {KeybindAction::WindowCyclePrimaryExtent, with<&actions::cycleWidth, 1>},
        {KeybindAction::WindowCyclePrimaryExtentBack, with<&actions::cycleWidth, -1>},
        {KeybindAction::WindowSetPrimaryExtent, &actions::setWidth},
        {KeybindAction::ToggleMaximize, &actions::toggleMaximize},
        {KeybindAction::ToggleMaximizeToEdges, &actions::toggleMaximizeToEdges},
        {KeybindAction::ToggleFullscreen, &actions::toggleFullscreen},
        {KeybindAction::ToggleWindowedFullscreen, &actions::toggleWindowedFullscreen},
        {KeybindAction::ToggleFloating, &actions::toggleFloating},
        {KeybindAction::TogglePinned, &actions::togglePinned},
        {KeybindAction::WindowFocusNext, with<&actions::focusInCycle, 1>},
        {KeybindAction::WorkspaceSwitch, &actions::switchWorkspace},
        {KeybindAction::WindowMoveToWorkspace, with<&actions::sendWindowToWorkspace, true>},
        {KeybindAction::WindowMoveToWorkspaceSilent, with<&actions::sendWindowToWorkspace, false>},
        {KeybindAction::WindowMoveToWorkspaceSilentNext, with<&actions::sendWindowToWorkspaceStep, 1, false>},
        {KeybindAction::WindowMoveToWorkspaceSilentPrevious, with<&actions::sendWindowToWorkspaceStep, -1, false>},
        {KeybindAction::WindowMoveToWorkspaceNext, with<&actions::sendWindowToWorkspaceStep, 1, true>},
        {KeybindAction::WindowMoveToWorkspacePrevious, with<&actions::sendWindowToWorkspaceStep, -1, true>},
        {KeybindAction::ConfigReload, &actions::reloadConfiguration},
        {KeybindAction::CursorHide, &actions::hideCursor},
        {KeybindAction::CursorShow, &actions::showCursor},
        {KeybindAction::ZoomIn, with<&actions::zoom, 1>},
        {KeybindAction::ZoomOut, with<&actions::zoom, -1>},
        {KeybindAction::ZoomReset, &actions::resetZoom},
        {KeybindAction::ScreenCastClear, &actions::clearScreenCast},
        {KeybindAction::ScreenCastSetOutput, &actions::castOutput},
        {KeybindAction::ScreenCastSetWindow, &actions::castWindow},
        {KeybindAction::ScreenCastFollowWindow, &actions::castFocusedWindow},
        {KeybindAction::ScreenCastFollowOutput, &actions::castFocusedOutput},
        {KeybindAction::ScreenCastFollowStop, &actions::stopFollowingScreenCast},
        {KeybindAction::KeyboardLayoutNext, &actions::nextKeyboardLayout},
        {KeybindAction::KeyboardLayoutSet, &actions::setKeyboardLayout},
        {KeybindAction::ShortcutsInhibitToggle, &actions::toggleShortcutsInhibit},
        {KeybindAction::LayoutScrollDrag, &actions::startPointerDrag},
        {KeybindAction::LayoutScrollLeft, with<&actions::scrollLayout, -1>},
        {KeybindAction::LayoutScrollRight, with<&actions::scrollLayout, 1>},
        {KeybindAction::LayoutScrollUp, with<&actions::scrollLayout, -1>},
        {KeybindAction::LayoutScrollDown, with<&actions::scrollLayout, 1>},
        {KeybindAction::OverviewToggle, &actions::toggleOverview},
        {KeybindAction::OverviewOpen, &actions::openOverview},
        {KeybindAction::OverviewClose, &actions::closeOverview},
        {KeybindAction::WindowSwitcherOpen, &actions::runSwitcher},
        {KeybindAction::WindowSwitcherClose, &actions::closeSwitcher},
        {KeybindAction::WindowSwitcherCycle, &actions::runSwitcher},
        {KeybindAction::WindowSwitcherHold, &actions::runSwitcher},
        {KeybindAction::CheatsheetToggle, &actions::toggleCheatsheet},
        {KeybindAction::CheatsheetOpen, &actions::openCheatsheet},
        {KeybindAction::CheatsheetClose, &actions::closeCheatsheet},
        {KeybindAction::WindowMoveToScratchpad, &actions::sendToScratchpad},
        {KeybindAction::ScratchpadToggle, &actions::toggleScratchpad},
        {KeybindAction::WindowRestoreFromScratchpad, &actions::restoreFromScratchpad},
        {KeybindAction::WindowToggleScratchpad, &actions::toggleInScratchpad},
        {KeybindAction::ScratchpadFocusNext, &actions::focusNextInScratchpad},
        {KeybindAction::Submap, &actions::changeSubmap},
        {KeybindAction::WindowFocusId, &actions::focusWindow},
        {KeybindAction::WindowFocusWarpId, &actions::focusWindowAndWarp},
        {KeybindAction::WorkspaceNext, with<&actions::switchWorkspaceStep, 1>},
        {KeybindAction::WorkspacePrevious, with<&actions::switchWorkspaceStep, -1>},
        {KeybindAction::OutputFocusLeft, with<&actions::focusOutputTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::OutputFocusRight, with<&actions::focusOutputTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::OutputFocusUp, with<&actions::focusOutputTowards, WLR_DIRECTION_UP>},
        {KeybindAction::OutputFocusDown, with<&actions::focusOutputTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::OutputFocusNext, with<&actions::focusOutputStep, 1>},
        {KeybindAction::OutputFocusPrevious, with<&actions::focusOutputStep, -1>},
        {KeybindAction::WindowMoveToOutputLeft, with<&actions::sendWindowToOutputTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowMoveToOutputRight, with<&actions::sendWindowToOutputTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowMoveToOutputUp, with<&actions::sendWindowToOutputTowards, WLR_DIRECTION_UP>},
        {KeybindAction::WindowMoveToOutputDown, with<&actions::sendWindowToOutputTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::WindowMoveToOutputNext, with<&actions::sendWindowToOutputStep, 1>},
        {KeybindAction::WindowMoveToOutputPrevious, with<&actions::sendWindowToOutputStep, -1>},
        {KeybindAction::ColumnMoveToOutputLeft, with<&actions::sendColumnToOutputTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::ColumnMoveToOutputRight, with<&actions::sendColumnToOutputTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::ColumnMoveToOutputUp, with<&actions::sendColumnToOutputTowards, WLR_DIRECTION_UP>},
        {KeybindAction::ColumnMoveToOutputDown, with<&actions::sendColumnToOutputTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceMoveToOutput, &actions::sendWorkspaceToOutput},
        {KeybindAction::WorkspaceMoveToOutputLeft, with<&actions::sendWorkspaceToOutputTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::WorkspaceMoveToOutputRight, with<&actions::sendWorkspaceToOutputTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WorkspaceMoveToOutputUp, with<&actions::sendWorkspaceToOutputTowards, WLR_DIRECTION_UP>},
        {KeybindAction::WorkspaceMoveToOutputDown, with<&actions::sendWorkspaceToOutputTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceMoveToOutputNext, with<&actions::sendWorkspaceToOutputStep, 1>},
        {KeybindAction::WorkspaceMoveToOutputPrevious, with<&actions::sendWorkspaceToOutputStep, -1>},
        {KeybindAction::WorkspaceSwapActiveOutputLeft, with<&actions::swapOutputTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::WorkspaceSwapActiveOutputRight, with<&actions::swapOutputTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WorkspaceSwapActiveOutputUp, with<&actions::swapOutputTowards, WLR_DIRECTION_UP>},
        {KeybindAction::WorkspaceSwapActiveOutputDown, with<&actions::swapOutputTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::WorkspaceSwapActiveOutputNext, with<&actions::swapOutputStep, 1>},
        {KeybindAction::WorkspaceSwapActiveOutputPrevious, with<&actions::swapOutputStep, -1>},
        {KeybindAction::WorkspaceSwap, &actions::swapWorkspace},
        {KeybindAction::WindowModifyPrimaryExtent, &actions::modifyWidth},
        {KeybindAction::WindowCenter, &actions::centerWindow},
        {KeybindAction::WindowMoveTo, &actions::moveWindowTo},
        {KeybindAction::WindowMoveBy, &actions::moveWindowBy},
        {KeybindAction::WindowMoveDrag, &actions::startPointerDrag},
        {KeybindAction::WindowResizeDrag, &actions::startPointerDrag},
        {KeybindAction::WorkspaceSetLayout, &actions::setLayout},
        {KeybindAction::DpmsOff, with<&actions::setOutputPower, false>},
        {KeybindAction::DpmsOn, with<&actions::setOutputPower, true>},
        {KeybindAction::OutputDisable, with<&actions::setOutputEnabled, false>},
        {KeybindAction::OutputEnable, with<&actions::setOutputEnabled, true>},
        {KeybindAction::OutputToggle, &actions::toggleOutput},
        {KeybindAction::WorkspaceMoveDown, with<&actions::reorderWorkspace, 1>},
        {KeybindAction::WorkspaceMoveUp, with<&actions::reorderWorkspace, -1>},
        {KeybindAction::ColumnCenter, &actions::centerColumn},
        {KeybindAction::ColumnFocusFirst, with<&actions::focusColumnEnd, -1>},
        {KeybindAction::ColumnFocusLast, with<&actions::focusColumnEnd, 1>},
        {KeybindAction::ColumnMoveToFirst, with<&actions::moveColumnToEnd, -1>},
        {KeybindAction::ColumnMoveToLast, with<&actions::moveColumnToEnd, 1>},
        {KeybindAction::WindowFocusPrevious, with<&actions::focusInCycle, -1>},
        {KeybindAction::WindowSwapNext, with<&actions::swapInCycle, 1>},
        {KeybindAction::WindowSwapPrevious, with<&actions::swapInCycle, -1>},
        {KeybindAction::WindowSwapLeft, with<&actions::swapTowards, WLR_DIRECTION_LEFT>},
        {KeybindAction::WindowSwapRight, with<&actions::swapTowards, WLR_DIRECTION_RIGHT>},
        {KeybindAction::WindowSwapUp, with<&actions::swapTowards, WLR_DIRECTION_UP>},
        {KeybindAction::WindowSwapDown, with<&actions::swapTowards, WLR_DIRECTION_DOWN>},
        {KeybindAction::LayoutMasterCountIncrease, with<&actions::changeMasterCount, 1>},
        {KeybindAction::LayoutMasterCountDecrease, with<&actions::changeMasterCount, -1>},
        {KeybindAction::WindowSetSecondaryExtent, &actions::setHeight},
        {KeybindAction::WindowModifySecondaryExtent, &actions::modifyHeight},
        {KeybindAction::WindowModifyWidthLeft, with<&actions::resizeEdge, WLR_EDGE_LEFT>},
        {KeybindAction::WindowModifyWidthRight, with<&actions::resizeEdge, WLR_EDGE_RIGHT>},
        {KeybindAction::WindowModifyHeightUp, with<&actions::resizeEdge, WLR_EDGE_TOP>},
        {KeybindAction::WindowModifyHeightDown, with<&actions::resizeEdge, WLR_EDGE_BOTTOM>},
        {KeybindAction::WindowMoveSplit, &actions::moveSplit},
        {KeybindAction::WindowCycleSecondaryExtent, with<&actions::cycleHeight, 1>},
        {KeybindAction::WindowCycleSecondaryExtentBack, with<&actions::cycleHeight, -1>},
        {KeybindAction::WindowFocusLast, &actions::focusLastWindow},
        {KeybindAction::WorkspaceFocusLast, &actions::switchToLastWorkspace},
        {KeybindAction::EffectBackdropSet, with<&actions::changeEffect, EffectKind::Backdrop, EffectSlotAction::Set>},
        {KeybindAction::EffectBackdropCycle,
         with<&actions::changeEffect, EffectKind::Backdrop, EffectSlotAction::Cycle>},
        {KeybindAction::EffectBackdropToggle,
         with<&actions::changeEffect, EffectKind::Backdrop, EffectSlotAction::Toggle>},
        {KeybindAction::EffectBackdropReset,
         with<&actions::changeEffect, EffectKind::Backdrop, EffectSlotAction::Reset>},
        {KeybindAction::EffectWindowSet, with<&actions::changeEffect, EffectKind::Window, EffectSlotAction::Set>},
        {KeybindAction::EffectWindowCycle, with<&actions::changeEffect, EffectKind::Window, EffectSlotAction::Cycle>},
        {KeybindAction::EffectWindowToggle, with<&actions::changeEffect, EffectKind::Window, EffectSlotAction::Toggle>},
        {KeybindAction::EffectWindowReset, with<&actions::changeEffect, EffectKind::Window, EffectSlotAction::Reset>},
        {KeybindAction::EffectBorderSet, with<&actions::changeEffect, EffectKind::Border, EffectSlotAction::Set>},
        {KeybindAction::EffectBorderCycle, with<&actions::changeEffect, EffectKind::Border, EffectSlotAction::Cycle>},
        {KeybindAction::EffectBorderToggle, with<&actions::changeEffect, EffectKind::Border, EffectSlotAction::Toggle>},
        {KeybindAction::EffectBorderReset, with<&actions::changeEffect, EffectKind::Border, EffectSlotAction::Reset>},
        {KeybindAction::EffectScreenSet, with<&actions::changeEffect, EffectKind::Screen, EffectSlotAction::Set>},
        {KeybindAction::EffectScreenCycle, with<&actions::changeEffect, EffectKind::Screen, EffectSlotAction::Cycle>},
        {KeybindAction::EffectScreenToggle, with<&actions::changeEffect, EffectKind::Screen, EffectSlotAction::Toggle>},
        {KeybindAction::EffectScreenReset, with<&actions::changeEffect, EffectKind::Screen, EffectSlotAction::Reset>},
        {KeybindAction::EffectCursorSet, with<&actions::changeEffect, EffectKind::Cursor, EffectSlotAction::Set>},
        {KeybindAction::EffectCursorCycle, with<&actions::changeEffect, EffectKind::Cursor, EffectSlotAction::Cycle>},
        {KeybindAction::EffectCursorToggle, with<&actions::changeEffect, EffectKind::Cursor, EffectSlotAction::Toggle>},
        {KeybindAction::EffectCursorReset, with<&actions::changeEffect, EffectKind::Cursor, EffectSlotAction::Reset>},
        {KeybindAction::ColumnToggleTabbed, &actions::toggleColumnTabbed},
        {KeybindAction::ColumnSetDisplay, &actions::setColumnDisplay},
        {KeybindAction::ColumnFocusTabNext, with<&actions::focusTabStep, 1>},
        {KeybindAction::ColumnFocusTabPrevious, with<&actions::focusTabStep, -1>},
        {KeybindAction::ColumnFocusTab, &actions::focusTab},
        {KeybindAction::ColumnMoveTabNext, with<&actions::moveTab, 1>},
        {KeybindAction::ColumnMoveTabPrevious, with<&actions::moveTab, -1>},
        {KeybindAction::ColumnToggleTabBar, &actions::toggleTabBar},
        {KeybindAction::ColumnShowTabBar, with<&actions::showTabBar, true>},
        {KeybindAction::ColumnHideTabBar, with<&actions::showTabBar, false>},
        {KeybindAction::ScratchpadWindowShowNext, with<&actions::showScratchpadWindow, 1>},
        {KeybindAction::ScratchpadWindowShowPrevious, with<&actions::showScratchpadWindow, -1>},
        {KeybindAction::ScratchpadWindowCycle, with<&actions::cycleScratchpadWindow, 1>},
        {KeybindAction::ScratchpadWindowCyclePrevious, with<&actions::cycleScratchpadWindow, -1>},
        {KeybindAction::LayoutToggleSplit, &actions::toggleSplit},
        {KeybindAction::OutputSdrWhite, &actions::setSdrWhite},
        {KeybindAction::WindowSetRegion, &actions::setRegion},
        {KeybindAction::WindowClearRegion, &actions::clearRegion},
        {KeybindAction::WorkspaceArrange, &actions::arrangeWindows},
        {KeybindAction::WorkspaceReturnHome, &actions::returnWorkspaceHome},
        {KeybindAction::SpawnFloating, &actions::spawn},
        {KeybindAction::ScreenshotOutput, &actions::takeScreenshot},
        {KeybindAction::ScreenshotAll, &actions::takeScreenshot},
        {KeybindAction::ScreenshotWindow, &actions::takeScreenshot},
        {KeybindAction::ScreenshotRegion, &actions::takeScreenshot},
        {KeybindAction::WindowSetOpacity, &actions::setOpacity},
        {KeybindAction::WindowModifyOpacity, &actions::modifyOpacity},
        {KeybindAction::DwellClickToggle, &actions::toggleDwellClick},
        {KeybindAction::DwellClickSetMode, &actions::setDwellClickMode},
        {KeybindAction::DwellClickToggleLock, &actions::toggleDwellClickLock},
        {KeybindAction::DwellClickCancelDrag, &actions::cancelDwellClickDrag},
    };

    // Indexed by action. A duplicate, missing or sentinel entry fails to compile.
    consteval auto indexActionHandlers() {
      std::array<ActionHandlerFn, std::to_underlying(KeybindAction::Count)> handlers{};
      for (const ActionHandler& entry : kActionHandlerList) {
        if (entry.action == KeybindAction::None || entry.action == KeybindAction::Count) {
          throw "a sentinel is no action";
        }
        ActionHandlerFn& slot = handlers[static_cast<size_t>(entry.action)];
        if (slot != nullptr) {
          throw "duplicate action handler";
        }
        slot = entry.run;
      }
      if (std::size(kActionHandlerList) != handlers.size() - 1) {
        throw "action without a handler";
      }
      return handlers;
    }

    constexpr auto kActionHandlers = indexActionHandlers();

  } // namespace

  ActionHandlerFn actionHandlerFor(KeybindAction action) {
    const auto index = static_cast<size_t>(action);
    return index < kActionHandlers.size() ? kActionHandlers[index] : nullptr;
  }

} // namespace umbriel
