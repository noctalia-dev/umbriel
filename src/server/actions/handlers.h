#pragma once

#include "config/keybind.h"
#include "scene/effect_selection.h"
#include "wlr.h"

#include <cstdint>
#include <string>
#include <utility>

namespace umbriel {

  class Server;

  // The action handlers behind actionHandlerFor(), by the file that holds them. Each resolves what the bind acts on and
  // hands it to its owner. They return whether the action was consumed; see ActionHandlerFn. A step is negative towards
  // the left, top or start.
  namespace actions {

    // Consumes the action, with a message for the caller.
    inline bool reject(std::string* error, std::string message) {
      if (error != nullptr) {
        *error = std::move(message);
      }
      return true;
    }
    // Leaves the input that triggered the action to its client, with a message for the caller.
    inline bool decline(std::string* error, std::string message) {
      reject(error, std::move(message));
      return false;
    }

    // focus.cpp
    bool focusTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool focusTowardsOrOutput(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool focusTowardsOrWorkspace(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool focusInCycle(Server& server, const Keybind& bind, std::string* error, int step);
    bool focusColumnEnd(Server& server, const Keybind& bind, std::string* error, int step);
    bool focusTabStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool focusTab(Server& server, const Keybind& bind, std::string* error);
    bool focusAcrossLayers(Server& server, const Keybind& bind, std::string* error);
    bool focusLastWindow(Server& server, const Keybind& bind, std::string* error);
    bool focusWindow(Server& server, const Keybind& bind, std::string* error);
    bool focusWindowAndWarp(Server& server, const Keybind& bind, std::string* error);

    // windows.cpp
    bool closeWindow(Server& server, const Keybind& bind, std::string* error);
    bool killWindow(Server& server, const Keybind& bind, std::string* error);
    bool minimizeWindow(Server& server, const Keybind& bind, std::string* error);
    bool restoreMinimized(Server& server, const Keybind& bind, std::string* error);
    bool setOpacity(Server& server, const Keybind& bind, std::string* error);
    bool modifyOpacity(Server& server, const Keybind& bind, std::string* error);
    bool toggleMaximize(Server& server, const Keybind& bind, std::string* error);
    bool toggleMaximizeToEdges(Server& server, const Keybind& bind, std::string* error);
    bool toggleFullscreen(Server& server, const Keybind& bind, std::string* error);
    bool toggleWindowedFullscreen(Server& server, const Keybind& bind, std::string* error);
    bool toggleFloating(Server& server, const Keybind& bind, std::string* error);
    bool togglePinned(Server& server, const Keybind& bind, std::string* error);
    bool setRegion(Server& server, const Keybind& bind, std::string* error);
    bool clearRegion(Server& server, const Keybind& bind, std::string* error);
    bool centerWindow(Server& server, const Keybind& bind, std::string* error);
    bool moveWindowTo(Server& server, const Keybind& bind, std::string* error);
    bool moveWindowBy(Server& server, const Keybind& bind, std::string* error);

    // layout.cpp
    bool moveWindow(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool moveWindowOrOutput(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool moveWindowOrWorkspace(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool moveColumn(Server& server, const Keybind& bind, std::string* error, int step);
    bool moveColumnToEnd(Server& server, const Keybind& bind, std::string* error, int step);
    bool consumeWindow(Server& server, const Keybind& bind, std::string* error, int step);
    bool consumeOrExpelWindow(Server& server, const Keybind& bind, std::string* error, int step);
    bool consumeNeighbor(Server& server, const Keybind& bind, std::string* error, int step);
    bool swapInCycle(Server& server, const Keybind& bind, std::string* error, int step);
    bool swapTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool cycleWidth(Server& server, const Keybind& bind, std::string* error, int step);
    bool cycleHeight(Server& server, const Keybind& bind, std::string* error, int step);
    bool setWidth(Server& server, const Keybind& bind, std::string* error);
    bool setHeight(Server& server, const Keybind& bind, std::string* error);
    bool modifyWidth(Server& server, const Keybind& bind, std::string* error);
    bool modifyHeight(Server& server, const Keybind& bind, std::string* error);
    bool resizeEdge(Server& server, const Keybind& bind, std::string* error, uint32_t edge);
    bool moveSplit(Server& server, const Keybind& bind, std::string* error);
    bool centerColumn(Server& server, const Keybind& bind, std::string* error);
    bool toggleColumnTabbed(Server& server, const Keybind& bind, std::string* error);
    bool setColumnDisplay(Server& server, const Keybind& bind, std::string* error);
    bool moveTab(Server& server, const Keybind& bind, std::string* error, int step);
    bool toggleTabBar(Server& server, const Keybind& bind, std::string* error);
    bool showTabBar(Server& server, const Keybind& bind, std::string* error, bool shown);
    bool changeMasterCount(Server& server, const Keybind& bind, std::string* error, int step);
    bool toggleSplit(Server& server, const Keybind& bind, std::string* error);
    bool setLayout(Server& server, const Keybind& bind, std::string* error);
    bool arrangeWindows(Server& server, const Keybind& bind, std::string* error);
    bool scrollLayout(Server& server, const Keybind& bind, std::string* error, int step);

    // workspaces.cpp
    bool switchWorkspace(Server& server, const Keybind& bind, std::string* error);
    bool switchWorkspaceStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool switchToLastWorkspace(Server& server, const Keybind& bind, std::string* error);
    bool sendWindowToWorkspace(Server& server, const Keybind& bind, std::string* error, bool follow);
    bool sendWindowToWorkspaceStep(Server& server, const Keybind& bind, std::string* error, int step, bool follow);
    bool sendColumnToWorkspace(Server& server, const Keybind& bind, std::string* error);
    bool sendColumnToWorkspaceStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool reorderWorkspace(Server& server, const Keybind& bind, std::string* error, int step);
    bool swapWorkspace(Server& server, const Keybind& bind, std::string* error);
    bool returnWorkspaceHome(Server& server, const Keybind& bind, std::string* error);
    bool toggleShowDesktop(Server& server, const Keybind& bind, std::string* error);

    // outputs.cpp
    bool focusOutputTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool focusOutputStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool sendWindowToOutputTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool sendWindowToOutputStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool sendColumnToOutputTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool sendWorkspaceToOutput(Server& server, const Keybind& bind, std::string* error);
    bool sendWorkspaceToOutputTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool sendWorkspaceToOutputStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool swapOutputTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction);
    bool swapOutputStep(Server& server, const Keybind& bind, std::string* error, int step);
    bool setOutputPower(Server& server, const Keybind& bind, std::string* error, bool powered);
    bool toggleOutput(Server& server, const Keybind& bind, std::string* error);
    bool setOutputEnabled(Server& server, const Keybind& bind, std::string* error, bool enabled);
    bool setSdrWhite(Server& server, const Keybind& bind, std::string* error);
    bool zoom(Server& server, const Keybind& bind, std::string* error, int direction);
    bool resetZoom(Server& server, const Keybind& bind, std::string* error);

    // scratchpads.cpp
    bool sendToScratchpad(Server& server, const Keybind& bind, std::string* error);
    bool restoreFromScratchpad(Server& server, const Keybind& bind, std::string* error);
    bool toggleInScratchpad(Server& server, const Keybind& bind, std::string* error);
    bool toggleScratchpad(Server& server, const Keybind& bind, std::string* error);
    bool focusNextInScratchpad(Server& server, const Keybind& bind, std::string* error);
    bool showScratchpadWindow(Server& server, const Keybind& bind, std::string* error, int step);
    bool cycleScratchpadWindow(Server& server, const Keybind& bind, std::string* error, int step);

    // overview.cpp
    bool toggleOverview(Server& server, const Keybind& bind, std::string* error);
    bool openOverview(Server& server, const Keybind& bind, std::string* error);
    bool closeOverview(Server& server, const Keybind& bind, std::string* error);
    bool runSwitcher(Server& server, const Keybind& bind, std::string* error);
    bool closeSwitcher(Server& server, const Keybind& bind, std::string* error);
    bool toggleCheatsheet(Server& server, const Keybind& bind, std::string* error);
    bool openCheatsheet(Server& server, const Keybind& bind, std::string* error);
    bool closeCheatsheet(Server& server, const Keybind& bind, std::string* error);

    // capture.cpp
    bool takeScreenshot(Server& server, const Keybind& bind, std::string* error);
    bool clearScreenCast(Server& server, const Keybind& bind, std::string* error);
    bool castWindow(Server& server, const Keybind& bind, std::string* error);
    bool castOutput(Server& server, const Keybind& bind, std::string* error);
    bool castFocusedWindow(Server& server, const Keybind& bind, std::string* error);
    bool castFocusedOutput(Server& server, const Keybind& bind, std::string* error);
    bool stopFollowingScreenCast(Server& server, const Keybind& bind, std::string* error);

    // input.cpp
    bool hideCursor(Server& server, const Keybind& bind, std::string* error);
    bool showCursor(Server& server, const Keybind& bind, std::string* error);
    bool nextKeyboardLayout(Server& server, const Keybind& bind, std::string* error);
    bool setKeyboardLayout(Server& server, const Keybind& bind, std::string* error);
    bool toggleShortcutsInhibit(Server& server, const Keybind& bind, std::string* error);
    bool changeSubmap(Server& server, const Keybind& bind, std::string* error);
    bool startPointerDrag(Server& server, const Keybind& bind, std::string* error);
    bool toggleDwellClick(Server& server, const Keybind& bind, std::string* error);
    bool setDwellClickMode(Server& server, const Keybind& bind, std::string* error);
    bool toggleDwellClickLock(Server& server, const Keybind& bind, std::string* error);
    bool cancelDwellClickDrag(Server& server, const Keybind& bind, std::string* error);

    // effects.cpp
    bool
    changeEffect(Server& server, const Keybind& bind, std::string* error, EffectKind kind, EffectSlotAction action);

    // session.cpp
    bool spawn(Server& server, const Keybind& bind, std::string* error);
    bool lockSession(Server& server, const Keybind& bind, std::string* error);
    bool quitSession(Server& server, const Keybind& bind, std::string* error);
    bool reloadConfiguration(Server& server, const Keybind& bind, std::string* error);

  } // namespace actions

} // namespace umbriel
