#include "server/ipc/harness_commands.h"

#include "core/animation_clock.h"
#include "input/cursor.h"
#include "output/output.h"
#include "output/output_topology.h"
#include "scene/desktop_outputs.h"
#include "scene/output_effects.h"
#include "scene/quit_confirm.h"
#include "server/ipc/subscriptions.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    // These commands parse their words as one whitespace-separated stream.
    std::string joinArgs(IpcArgs args) {
      std::string joined;
      for (const auto& arg : args) {
        if (!joined.empty()) {
          joined += ' ';
        }
        joined += arg;
      }
      return joined;
    }

    bool onOrOff(IpcArgs args) { return args.size() == 1 && (args.front() == "on" || args.front() == "off"); }

    // Runs `inject` with the count of a command that takes '<output> <count>'.
    nlohmann::json injectFailures(
        const OutputTopology& topology, IpcArgs args, std::string_view command, void (Output::*inject)(unsigned)
    ) {
      std::istringstream stream{joinArgs(args)};
      std::string name;
      unsigned count = 0;
      if (!(stream >> name >> count)) {
        return ipcError(std::string(command) + " needs '<output> <count>'");
      }
      for (const auto& output : topology.all()) {
        if (name == output->wlr()->name) {
          (output.get()->*inject)(count);
          return ipcOk();
        }
      }
      return ipcError("no such output: " + name);
    }
  } // namespace

  nlohmann::json clockAdvance(AnimationClock& clock, IpcArgs args) {
    if (args.size() != 1) {
      return ipcError("usage: clock-advance <ms>");
    }
    const std::string& arg = args.front();
    uint64_t ms = 0;
    const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), ms);
    if (error != std::errc{} || end != arg.data() + arg.size() || ms == 0) {
      return ipcError("clock-advance needs a positive number of milliseconds, got '" + arg + "'");
    }
    if (!clock.advance(ms)) {
      return ipcError("the animation clock is not frozen");
    }
    return ipcOk();
  }

  nlohmann::json
  swipeForTest(wlr_cursor* cursor, const DesktopOutputs& outputs, const WorkspaceInventory& inventory, IpcArgs args) {
    std::istringstream input{joinArgs(args)};
    std::string phase;
    uint32_t time = 0;
    double dx = 0, dy = 0;
    int cancelled = 0;
    // The updates and the end of a swipe carry the finger count it began with.
    static uint32_t swipeFingers = 3;
    input >> phase >> time;
    uint32_t fingers = phase == "begin" ? 3 : swipeFingers;
    if (phase == "begin" && !input.eof()) {
      input >> fingers;
    } else if (phase == "update") {
      input >> dx >> dy;
    } else if (phase == "end") {
      input >> cancelled;
    }
    std::string extra;
    if (input.fail()
        || (input >> extra)
        || !std::isfinite(dx)
        || !std::isfinite(dy)
        || (phase != "begin" && phase != "update" && phase != "end")
        || (cancelled != 0 && cancelled != 1)
        || fingers < 3
        || fingers > 5) {
      return ipcError("expected begin <ms> [fingers], update <ms> <dx> <dy>, or end <ms> <cancelled:0|1>");
    }
    if (phase == "begin") {
      swipeFingers = fingers;
      wlr_pointer_swipe_begin_event event{.pointer = nullptr, .time_msec = time, .fingers = fingers};
      wl_signal_emit_mutable(&cursor->events.swipe_begin, &event);
    } else if (phase == "update") {
      wlr_pointer_swipe_update_event event{
          .pointer = nullptr, .time_msec = time, .fingers = fingers, .dx = dx, .dy = dy
      };
      wl_signal_emit_mutable(&cursor->events.swipe_update, &event);
    } else {
      wlr_pointer_swipe_end_event event{.pointer = nullptr, .time_msec = time, .cancelled = cancelled != 0};
      wl_signal_emit_mutable(&cursor->events.swipe_end, &event);
    }
    const WorkspaceGroup* group = inventory.groupOn(outputs.preferred());
    return ipcOk({
        {"fingers", fingers},
        {"progress", group != nullptr ? group->slide().progress() : 0.0},
        {"reveal", group != nullptr && group->slide().revealing()},
    });
  }

  nlohmann::json pinchForTest(wlr_cursor* cursor, IpcArgs args) {
    std::istringstream input{joinArgs(args)};
    std::string phase;
    uint32_t time = 0;
    double scale = 1.0;
    int cancelled = 0;
    uint32_t fingers = 3;
    input >> phase >> time;
    if (phase == "begin" && !input.eof()) {
      input >> fingers;
    } else if (phase == "update") {
      input >> scale;
    } else if (phase == "end") {
      input >> cancelled;
    }
    std::string extra;
    if (input.fail()
        || (input >> extra)
        || !std::isfinite(scale)
        || scale <= 0.0
        || (phase != "begin" && phase != "update" && phase != "end")
        || (cancelled != 0 && cancelled != 1)
        || fingers < 3
        || fingers > 5) {
      return ipcError("expected begin <ms> [fingers], update <ms> <scale>, or end <ms> <cancelled:0|1>");
    }
    if (phase == "begin") {
      wlr_pointer_pinch_begin_event event{.pointer = nullptr, .time_msec = time, .fingers = fingers};
      wl_signal_emit_mutable(&cursor->events.pinch_begin, &event);
    } else if (phase == "update") {
      wlr_pointer_pinch_update_event event{
          .pointer = nullptr,
          .time_msec = time,
          .fingers = fingers,
          .dx = 0.0,
          .dy = 0.0,
          .scale = scale,
          .rotation = 0.0,
      };
      wl_signal_emit_mutable(&cursor->events.pinch_update, &event);
    } else {
      wlr_pointer_pinch_end_event event{.pointer = nullptr, .time_msec = time, .cancelled = cancelled != 0};
      wl_signal_emit_mutable(&cursor->events.pinch_end, &event);
    }
    return ipcOk();
  }

  nlohmann::json animationCaptureFail(wlr_renderer* renderer, IpcArgs args) {
    if (!onOrOff(args)) {
      return ipcError("expected on or off");
    }
    fx_renderer_fail_animation_capture_for_test(renderer, args.front() == "on");
    return ipcOk();
  }

  nlohmann::json blurCompositeSplit(wlr_renderer* renderer, const OutputTopology& topology, IpcArgs args) {
    if (!onOrOff(args)) {
      return ipcError("expected on or off");
    }
    fx_renderer_split_blur_composite_for_test(renderer, args.front() == "on");
    for (const auto& output : topology.all()) {
      output->scheduleFullFrame();
    }
    return ipcOk();
  }

  nlohmann::json eventPacingHold(IpcSubscriptions& events, IpcArgs args) {
    if (!onOrOff(args)) {
      return ipcError("expected on or off");
    }
    events.setPacingHeld(args.front() == "on");
    return ipcOk();
  }

  nlohmann::json rendererRecover(wlr_renderer* renderer) {
    // Two losses before the recovery idle runs must still recreate the renderer once.
    wl_signal_emit_mutable(&renderer->events.lost, nullptr);
    wl_signal_emit_mutable(&renderer->events.lost, nullptr);
    return ipcOk();
  }

  nlohmann::json planeCursor(const OutputTopology& topology, IpcArgs args) {
    std::istringstream stream{joinArgs(args)};
    std::string name;
    double x = 0.0;
    double y = 0.0;
    int visible = 0;
    std::uint64_t image = 0;
    // Geometry and hotspot default to the 24x24 hotspot-0 cursor, so existing checks keep working unchanged.
    int width = 24;
    int height = 24;
    int hotspotX = 0;
    int hotspotY = 0;
    if (!(stream >> name >> x >> y >> visible >> image)) {
      return ipcError("plane-cursor needs '<output> <x> <y> <visible> <image> [width height hotspot_x hotspot_y]'");
    }
    if (!(stream >> width >> height >> hotspotX >> hotspotY)) {
      width = 24;
      height = 24;
      hotspotX = 0;
      hotspotY = 0;
    }
    for (const auto& output : topology.all()) {
      if (name != output->wlr()->name) {
        continue;
      }
      output->cursorPlane().setSampleForTest({
          .valid = false,
          .enabled = true,
          .visible = visible != 0,
          .x = x,
          .y = y,
          .width = width,
          .height = height,
          .hotspot_x = hotspotX,
          .hotspot_y = hotspotY,
          .image = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(image)),
      });
      wl_signal_emit_mutable(&output->wlr()->events.needs_frame, nullptr);
      return ipcOk();
    }
    return ipcError("no such output: " + name);
  }

  nlohmann::json outputCommitFail(const OutputTopology& topology, IpcArgs args) {
    return injectFailures(topology, args, "output-commit-fail", &Output::refuseCommitsForTest);
  }

  nlohmann::json outputFrameFail(const OutputTopology& topology, IpcArgs args) {
    return injectFailures(topology, args, "output-frame-fail", &Output::failFramesForTest);
  }

  nlohmann::json outputPreviewTimeout(OutputPreview& preview, IpcArgs args) {
    std::istringstream stream{joinArgs(args)};
    int ms = 0;
    if (!(stream >> ms) || ms < 0) {
      return ipcError("output-preview-timeout needs '<ms>'");
    }
    preview.setTimeoutForTest(ms);
    return ipcOk();
  }

  nlohmann::json confirmationFail(QuitConfirm& dialog, IpcArgs args) {
    if (!onOrOff(args)) {
      return ipcError("expected on or off");
    }
    dialog.setFailForTest(args.front() == "on");
    return ipcOk();
  }

  nlohmann::json effectFrames(const OutputTopology& topology) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : topology.all()) {
      outputs.push_back({
          {"name", output->wlr()->name},
          {"effect_frames", output->effects().framesDrawn()},
          {"eligible", output->effects().eligible()},
      });
    }
    return ipcOk({{"outputs", std::move(outputs)}});
  }

  nlohmann::json cursorState(const Cursor& cursor) {
    nlohmann::json image = nullptr;
    if (const std::optional<Cursor::RenderedCursorStateForTest> rendered = cursor.renderedCursorStateForTest()) {
      image = {
          {"texture_width", rendered->textureWidth},
          {"texture_height", rendered->textureHeight},
          {"render_width", rendered->renderWidth},
          {"render_height", rendered->renderHeight},
      };
    }
    return ipcOk({
        {"source", cursor.image().client().sourceForTest()},
        {"name", cursor.image().client().shape()},
        {"xwayland", cursor.image().client().xwaylandSurface()},
        {"image", std::move(image)},
    });
  }

} // namespace umbriel
