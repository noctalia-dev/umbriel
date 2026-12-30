#include "server/screenshot.h"

#include "config/action_parse.h"
#include "config/config.h"
#include "config/screenshot_options.h"
#include "core/log.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "lock/session_lock.h"
#include "output/frame_schedule.h"
#include "output/output.h"
#include "scene/desktop_outputs.h"
#include "server/screenshot_capture.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <variant>

namespace umbriel {
  namespace {
    constexpr Logger kLog("screenshot");

    bool toClient(const ScreenshotDestination& destination) {
      return std::holds_alternative<ScreenshotToClient>(destination);
    }

    // Why the image could never be delivered, or null.
    const char* destinationError(const ScreenshotDestination& destination) {
      const auto* user = std::get_if<ScreenshotToUser>(&destination);
      if (user == nullptr) {
        return nullptr;
      }
      if (user->path && (user->path->empty() || user->path->contains('\0'))) {
        return "invalid screenshot file path";
      }
      return user->copy || user->path ? nullptr : "no screenshot destination enabled";
    }

    bool capturableWhileLocked(ScreenshotTarget target) {
      return target == ScreenshotTarget::Output
          || target == ScreenshotTarget::Desktop
          || target == ScreenshotTarget::Outputs;
    }

    // Everything the frames cover. Empty when it does not fit layout coordinates.
    std::optional<wlr_box> desktopBounds(std::span<const ScreenshotFrame> frames) {
      constexpr int64_t kMaxSpan = ScreenshotCapture::kMaxPixels;
      int64_t left = INT32_MAX, top = INT32_MAX, right = INT32_MIN, bottom = INT32_MIN;
      for (const auto& frame : frames) {
        left = std::min<int64_t>(left, frame.box.x);
        top = std::min<int64_t>(top, frame.box.y);
        right = std::max(right, static_cast<int64_t>(frame.box.x) + frame.box.width);
        bottom = std::max(bottom, static_cast<int64_t>(frame.box.y) + frame.box.height);
      }
      if (right - left > kMaxSpan || bottom - top > kMaxSpan || right > INT32_MAX || bottom > INT32_MAX) {
        return std::nullopt;
      }
      return wlr_box{
          static_cast<int>(left), static_cast<int>(top), static_cast<int>(right - left), static_cast<int>(bottom - top)
      };
    }
  } // namespace

  ScreenshotScope screenshotScope(const SessionState& state, const SessionLock* lock, const wlr_session* session) {
    if (!outputFrameAllowed(state.stopping(), session)) {
      return ScreenshotScope::None;
    }
    // A pending lock may still show the desktop. Wait for secure frames on every output
    // (protocol/session_lock_handoff).
    if (state.hidden()) {
      return lock != nullptr && lock->locked() ? ScreenshotScope::LockScreen : ScreenshotScope::None;
    }
    return lock == nullptr ? ScreenshotScope::Desktop : ScreenshotScope::None;
  }

  struct Screenshots::Pending {
    ScreenshotCapture capture;
    ScreenshotTarget target = ScreenshotTarget::Desktop;
    ScreenshotDestination destination;
    ScreenshotScope scope = ScreenshotScope::None;
    SelectionAction action = SelectionAction::Default;
    // The desktop keeps moving during the choice and is rendered once it is made.
    bool live = false;
    // Where the captured window is on the desktop.
    wlr_fbox origin{};
  };

  Screenshots::Screenshots(
      wl_display* display, ScreenshotSelection& selection, const DesktopOutputs& outputs, const Cursor& cursor,
      wlr_scene_tree* lockRoot, Hooks hooks
  )
      : m_selection(selection), m_outputs(outputs), m_cursor(cursor), m_lockRoot(lockRoot), m_hooks(std::move(hooks)),
        m_encoder(
            wl_display_get_event_loop(display),
            {.finished = [this](EncodedScreenshot& image) { deliver(image); }, .failed = [this] { cancel(); }}
        ),
        m_protocol(
            display,
            {.admits = m_hooks.admits,
             .capture =
                 [this](const ScreenshotRequest& request) {
                   std::string error;
                   return capture(request, &error);
                 },
             .abandoned = [this] { abandonRequest(); }}
        ) {}

  Screenshots::~Screenshots() = default;

  bool Screenshots::take(const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<ScreenshotArg>(bind);
    if (arg == nullptr) {
      return ScreenshotProtocol::reject(error, "missing screenshot arguments");
    }
    // With one output there is nothing to choose from.
    const bool pick = arg->pick
        && std::ranges::count_if(m_outputs.all(), [](const auto& output) { return output->wlr()->enabled; }) != 1;
    const auto target = screenshotTarget(bind.action, pick);
    if (const auto* directory = arg->value(ScreenshotOption::Directory);
        directory != nullptr && !directory->starts_with('/') && !directory->starts_with("~/")) {
      return ScreenshotProtocol::reject(error, "the screenshot directory must be absolute or start with ~/");
    }
    if (arg->pipe.empty() && m_protocol.handlesActions()) {
      const auto request = m_protocol.handlerRequest(target, *arg, error);
      if (!request || !capture(*request, error)) {
        return false;
      }
      m_protocol.handlerStarted(target, *arg, m_hooks.scope() == ScreenshotScope::LockScreen);
      return true;
    }
    for (const auto& given : arg->options) {
      const auto& spec = screenshotOptionSpecs()[static_cast<size_t>(given.option)];
      if (spec.scope == ScreenshotOptionSpec::Scope::Shell) {
        return ScreenshotProtocol::reject(
            error, std::format("--{} needs a running shell that handles screenshots", spec.name)
        );
      }
    }
    return capture(screenshotRequest(target, *arg, config().screenshot), error);
  }

  bool Screenshots::capture(const ScreenshotRequest& request, std::string* error) {
    const auto reject = [error](const char* reason) { return ScreenshotProtocol::reject(error, reason); };
    const auto scope = m_hooks.scope();
    if (scope == ScreenshotScope::None) {
      return reject("cannot capture during a lock transition or inactive session");
    }
    if (m_selecting || m_queued) {
      return reject("a screenshot is already in progress");
    }
    if (scope == ScreenshotScope::LockScreen && !capturableWhileLocked(request.target)) {
      return reject("only output and desktop screenshots are available while locked");
    }
    const auto input = request.interactive() ? m_selection.input() : SelectionInput::Ready;
    if (input == SelectionInput::Blocked) {
      return reject("cannot select during another grab");
    }
    if (const char* reason = destinationError(request.destination)) {
      return reject(reason);
    }

    auto pending = render(request, scope, error);
    if (!pending) {
      return false;
    }
    auto& capture = pending->capture;
    const auto bounds = desktopBounds(capture.frames());
    if (!bounds) {
      return reject("screenshot bounds are too large");
    }
    if (scope == ScreenshotScope::Desktop
        && !pending->live
        && toClient(request.destination)
        && request.target != ScreenshotTarget::PickColor) {
      freezePointer(*pending);
    }
    if (request.interactive()) {
      return select(request, std::move(pending), *bounds, input == SelectionInput::WaitForRelease, error);
    }
    if (request.target == ScreenshotTarget::Outputs) {
      capture.composeSeparately(*m_cursor.wlr());
    } else if (capture.frames().size() == 1) {
      capture.composeFrame(pending->origin);
    } else if (!capture.composeArea(*bounds)) {
      return reject("screenshot bounds are too large");
    }
    return submit(std::move(pending)) || reject("could not submit screenshot");
  }

  std::unique_ptr<Screenshots::Pending>
  Screenshots::render(const ScreenshotRequest& request, ScreenshotScope scope, std::string* error) {
    const auto reject = [error](const char* reason) {
      ScreenshotProtocol::reject(error, reason);
      return nullptr;
    };
    auto pending = std::make_unique<Pending>();
    pending->target = request.target;
    pending->destination = request.destination;
    pending->scope = scope;
    pending->live = !request.freeze
        && (request.target == ScreenshotTarget::Region || request.target == ScreenshotTarget::PickOutput);
    if (toClient(request.destination)) {
      pending->capture.job().format = ScreenshotJob::Format::Rgba;
    }

    std::vector<DesktopOutput*> targets;
    // Never traverse the desktop underneath the lock, even when the locker leaves a transparent area.
    wlr_scene_node* root = scope == ScreenshotScope::LockScreen ? &m_lockRoot->node : nullptr;
    if (request.target == ScreenshotTarget::Window) {
      View* view = request.window != nullptr ? request.window : m_hooks.focusedWindow();
      if (view == nullptr || !view->mapped() || view->capture().blocked() || view->capture().tree() == nullptr) {
        return reject("no capturable window");
      }
      root = &view->capture().tree()->node;
      pending->origin = view->motion().presentedBox();
      targets.push_back(view->currentOutput());
    } else if (request.target == ScreenshotTarget::Output) {
      targets.push_back(request.output.empty() ? m_outputs.preferred() : m_outputs.named(request.output));
    } else {
      for (DesktopOutput* output : m_outputs.all()) {
        if (output->wlr()->enabled) {
          targets.push_back(output);
        }
      }
    }
    if (targets.empty()) {
      return reject("no enabled outputs");
    }
    const auto* user = std::get_if<ScreenshotToUser>(&request.destination);
    if (targets.size() > UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS
        || (user != nullptr && user->path && user->path->size() >= sizeof(ScreenshotJob::path))) {
      return reject("too many outputs or screenshot path too long");
    }
    for (auto* output : targets) {
      if (output == nullptr || output->sceneOutput() == nullptr) {
        return reject("unknown or unavailable output");
      }
      if (pending->live) {
        pending->capture.place(*output);
      } else if (!pending->capture.render(*output, root)) {
        return reject(pending->capture.tooLarge() ? "screenshot is too large" : "could not render screenshot");
      }
    }
    return pending;
  }

  void Screenshots::freezePointer(Pending& pending) {
    if (!m_cursor.image().visible()) {
      return;
    }
    const auto& cursor = *m_cursor.wlr();
    if (const auto* output = wlr_output_layout_output_at(m_outputs.layout(), cursor.x, cursor.y)) {
      pending.capture.freezePointer(*output, cursor);
    }
  }

  bool Screenshots::select(
      const ScreenshotRequest& request, std::unique_ptr<Pending> pending, const wlr_box& bounds, bool waitForRelease,
      std::string* error
  ) {
    using Mode = ScreenshotSelection::Mode;
    const bool region = request.target == ScreenshotTarget::Region;
    ScreenshotSelection::Request selection{
        .mode = region                                      ? Mode::Region
            : request.target == ScreenshotTarget::PickColor ? Mode::Color
                                                            : Mode::Output,
        .outputs = {},
        .bounds = bounds,
        .region = region ? request.region : RegionOptions{},
        .area = request.area,
        .confirm = request.confirm,
        .shortcuts = {},
        .waitForRelease = waitForRelease,
        .renderer = m_hooks.renderer(),
    };
    if (region) {
      selection.shortcuts = {
          .copy = !std::holds_alternative<ScreenshotToCommand>(request.destination),
          .save = toClient(request.destination),
      };
    }
    const auto& capture = pending->capture;
    selection.outputs.reserve(capture.frames().size());
    for (size_t i = 0; const auto& frame : capture.frames()) {
      selection.outputs.push_back({.box = frame.box, .scale = frame.scale, .image = capture.picture(i++)});
    }
    m_selecting = std::move(pending);
    m_encoder.expectJob(true);
    const auto begun =
        m_selection.begin(std::move(selection), [this](const auto& outcome) { finishSelection(outcome); });
    if (!begun) {
      m_selecting.reset();
      m_encoder.expectJob(false);
      return ScreenshotProtocol::reject(error, begun.error());
    }
    return true;
  }

  void Screenshots::finishSelection(const ScreenshotSelection::Outcome& outcome) {
    auto pending = std::move(m_selecting);
    m_encoder.expectJob(false);
    const bool client = toClient(pending->destination);
    const bool confirmed = outcome.action && m_hooks.scope() == ScreenshotScope::Desktop;
    // A dismissed area is still reported, so the client can offer it again.
    if (client && (confirmed || !outcome.action)) {
      m_protocol.region(outcome.area);
    }
    if (!confirmed) {
      if (client) {
        m_protocol.cancelled();
      }
      return;
    }
    if (pending->target == ScreenshotTarget::PickColor) {
      if (outcome.color) {
        m_protocol.color(*outcome.color);
      } else {
        m_protocol.failed();
      }
      return;
    }
    if (client) {
      pending->action = *outcome.action;
    } else if (*outcome.action == SelectionAction::Copy) {
      pending->destination = ScreenshotToUser{.copy = true, .path = std::nullopt};
    }
    if (!complete(*pending, outcome) || !submit(std::move(pending))) {
      if (client) {
        m_protocol.failed();
      }
      kLog.error("could not submit selection");
    }
  }

  bool Screenshots::complete(Pending& pending, const ScreenshotSelection::Outcome& outcome) {
    auto& capture = pending.capture;
    const bool pickedOutput = pending.target == ScreenshotTarget::PickOutput;
    if (pending.live) {
      // Resolve the outputs again, so the interaction never retains an output pointer.
      std::vector<DesktopOutput*> outputs;
      if (pickedOutput) {
        outputs.push_back(m_outputs.named(capture.outputName(outcome.output)));
      } else {
        for (DesktopOutput* output : m_outputs.all()) {
          if (!output->wlr()->enabled || !output->sceneOutput()) {
            continue;
          }
          const auto box = ScreenshotCapture::outputBox(*output);
          wlr_box hit{};
          if (wlr_box_intersection(&hit, &box, &outcome.area)) {
            outputs.push_back(output);
          }
        }
        capture.setTime(std::time(nullptr));
      }
      capture.restart();
      for (auto* output : outputs) {
        if (output == nullptr || output->sceneOutput() == nullptr || !capture.render(*output)) {
          return false;
        }
      }
      if (outputs.empty()) {
        return false;
      }
      if (toClient(pending.destination)) {
        freezePointer(pending);
      }
    } else if (pickedOutput) {
      capture.keepOnly(outcome.output);
    }
    if (pickedOutput) {
      capture.composeFrame();
      return true;
    }
    return capture.composeArea(outcome.area);
  }

  bool Screenshots::submit(std::unique_ptr<Pending> pending) {
    if (m_encoder.busy()) {
      m_queued = std::move(pending);
      return true;
    }
    return encode(*pending);
  }

  bool Screenshots::encode(Pending& pending) {
    auto& job = pending.capture.job();
    if (const auto* user = std::get_if<ScreenshotToUser>(&pending.destination); user != nullptr && user->path) {
      std::memcpy(job.path, user->path->c_str(), user->path->size() + 1);
    }
    if (!m_encoder.submit(job, wlr_renderer_get_drm_fd(m_hooks.renderer()))) {
      return false;
    }
    m_delivery = {
        .destination = std::move(pending.destination),
        .scope = pending.scope,
        .action = pending.action,
        .images = pending.capture.imageSizes(),
    };
    return true;
  }

  void Screenshots::deliver(EncodedScreenshot& image) {
    const auto delivery = std::exchange(m_delivery, {});
    const auto scope = m_hooks.scope();
    const auto current = [scope](ScreenshotScope captured) {
      return scope != ScreenshotScope::None && scope == captured;
    };
    if (!current(delivery.scope)) {
      if (toClient(delivery.destination)) {
        m_protocol.cancelled();
      }
    } else if (toClient(delivery.destination)) {
      m_protocol.image(image.image(), delivery.images, image.pointer(), delivery.action);
    } else if (const auto* piped = std::get_if<ScreenshotToCommand>(&delivery.destination)) {
      m_hooks.pipe(piped->command, image.image());
    } else if (const auto* user = std::get_if<ScreenshotToUser>(&delivery.destination); user != nullptr && user->copy) {
      m_hooks.copy(image.takeImage());
    }
    if (const auto next = std::move(m_queued)) {
      const bool client = toClient(next->destination);
      if ((!current(next->scope) || !encode(*next)) && client) {
        m_protocol.failed();
      }
    }
  }

  void Screenshots::abandonRequest() {
    // Disconnecting a shell must leave an independent shortcut's frame and destination intact.
    if (m_selecting && toClient(m_selecting->destination)) {
      m_selection.cancel();
    } else if (m_queued && toClient(m_queued->destination)) {
      m_queued.reset();
    } else if (toClient(m_delivery.destination)) {
      m_delivery.destination = ScreenshotDiscarded{};
    }
  }

  void Screenshots::cancel() {
    m_selection.cancel();
    if (toClient(m_delivery.destination) || (m_queued && toClient(m_queued->destination))) {
      m_protocol.failed();
    }
    m_queued.reset();
    m_delivery = {};
    m_encoder.stop();
  }
} // namespace umbriel
