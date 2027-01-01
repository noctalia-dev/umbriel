#pragma once

#include "server/ipc/reply.h"

struct wlr_cursor;
struct wlr_renderer;

namespace umbriel {

  class AnimationClock;
  class Cursor;
  class IpcSubscriptions;
  class DesktopOutputs;
  class OutputPreview;
  class OutputTopology;
  class QuitConfirm;
  class WorkspaceInventory;

  // Commands that exist only in builds with the test harness: they inject what a headless session cannot produce and
  // report what a client cannot see.

  nlohmann::json clockAdvance(AnimationClock& clock, IpcArgs args);
  nlohmann::json
  swipeForTest(wlr_cursor* cursor, const DesktopOutputs& outputs, const WorkspaceInventory& inventory, IpcArgs args);
  nlohmann::json pinchForTest(wlr_cursor* cursor, IpcArgs args);
  nlohmann::json animationCaptureFail(wlr_renderer* renderer, IpcArgs args);
  nlohmann::json blurCompositeSplit(wlr_renderer* renderer, const OutputTopology& topology, IpcArgs args);
  nlohmann::json eventPacingHold(IpcSubscriptions& events, IpcArgs args);
  nlohmann::json rendererRecover(wlr_renderer* renderer);
  nlohmann::json planeCursor(const OutputTopology& topology, IpcArgs args);
  nlohmann::json outputCommitFail(const OutputTopology& topology, IpcArgs args);
  nlohmann::json outputFrameFail(const OutputTopology& topology, IpcArgs args);
  nlohmann::json outputPreviewTimeout(OutputPreview& preview, IpcArgs args);
  nlohmann::json confirmationFail(QuitConfirm& dialog, IpcArgs args);
  nlohmann::json effectFrames(const OutputTopology& topology);
  nlohmann::json cursorState(const Cursor& cursor);

} // namespace umbriel
