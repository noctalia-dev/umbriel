#include "server/ipc.h"

#include "output/frame_schedule.h"
#include "server/activation.h"
#include "server/ipc/handlers.h"
#include "server/permissions.h"
#include "server/server.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <utility>

namespace umbriel {

  namespace {
    constexpr std::string_view kMalformed = R"({"err":"malformed request"})";

    // A request's `args`: present, an array, and strings only.
    std::optional<std::vector<std::string>> requestArgs(const nlohmann::json& request) {
      const auto args = request.find("args");
      if (args == request.end() || !args->is_array()) {
        return std::nullopt;
      }
      std::vector<std::string> result;
      result.reserve(args->size());
      for (const auto& arg : *args) {
        if (!arg.is_string()) {
          return std::nullopt;
        }
        result.push_back(arg.get<std::string>());
      }
      return result;
    }

    bool animationsStalled([[maybe_unused]] const AnimationClock& clock) {
#ifdef UMBRIEL_HARNESS
      return clock.frozen() && clock.active();
#else
      return false;
#endif
    }

    // The request's `cmd`, or nullptr when it names none.
    const std::string* commandName(const nlohmann::json& request) {
      const auto cmd = request.is_object() ? request.find("cmd") : request.end();
      return cmd != request.end() ? cmd->get_ptr<const std::string*>() : nullptr;
    }
  } // namespace

  Ipc::Ipc(Server& server, const std::string& waylandSocketName)
      : m_server(server),
        m_outputPreview(
            server.outputs(), wl_display_get_event_loop(server.display()),
            {
                .apply = [&server] { return server.configReload().previewOutputs(); },
                .accept = [&server](const ConfigReloadResult& result) { server.configReload().acceptPreview(result); },
            }
        ),
        m_events(
            wl_display_get_event_loop(server.display()),
            {
                .snapshot = [&server](IpcEvent event) { return ipcEventSnapshot(server, event); },
                .evict = [this](const IpcConnection& connection) { m_transport.close(connection); },
            }
        ),
        m_frameWaits(
            server.outputs(),
            {
                .settled = [&server] { return server.settled(); },
                .stalled = [&server] { return animationsStalled(server.animations()); },
            }
        ),
        m_liveInputs(
            server.effects(), server.outputs(),
            [&server] {
              return !server.sessionState().hidden()
                  && outputFrameAllowed(server.sessionState().stopping(), server.session());
            }
        ),
        m_transport(
            wl_display_get_event_loop(server.display()), waylandSocketName,
            {
                .request =
                    [this](IpcConnection& connection, std::string_view line) { return handle(connection, line); },
                .holdExpired = [this](IpcConnection& connection) { m_frameWaits.expire(connection); },
                .closed = [this](IpcConnection& connection) { closed(connection); },
            }
        ) {}

  void Ipc::stateChanged(StateEvent what) {
    switch (what) {
    case StateEvent::Overview:
      m_events.changed(IpcEvent::Overview);
      break;
    case StateEvent::SessionLock:
      m_events.changed(IpcEvent::SessionLock);
      break;
    case StateEvent::KeyboardLayout:
      m_events.changed(IpcEvent::KeyboardLayout);
      break;
    case StateEvent::Submap:
      m_events.changed(IpcEvent::Submap);
      break;
    case StateEvent::ScreenCast:
      m_events.changed(IpcEvent::ScreenCast);
      break;
    case StateEvent::Windows:
      m_events.changed(IpcEvent::Windows);
      break;
    case StateEvent::Workspaces:
      // Outputs report their active workspace and focus, which move with the workspace list; clients get them first.
      m_events.changed(IpcEvent::Outputs);
      m_events.changed(IpcEvent::Workspaces);
      break;
    case StateEvent::Layers:
      m_events.changed(IpcEvent::Layers);
      break;
    case StateEvent::Outputs:
      m_events.changed(IpcEvent::Outputs);
      break;
    case StateEvent::WindowCommitted:
      m_frameWaits.windowCommitted();
      break;
    }
  }

  std::optional<std::string> Ipc::handle(IpcConnection& connection, std::string_view line) {
    auto request = nlohmann::json::parse(line, nullptr, false);
    const std::string* name = commandName(request);
    const IpcCommandSpec* spec = name != nullptr ? findIpcCommand(*name) : nullptr;
    // A producer's connection carries nothing else, so what it sends is judged as input whatever it names.
    if (m_liveInputs.owns(connection) || (spec != nullptr && spec->execution == IpcExecution::Producer)) {
      return m_liveInputs.handle(
          connection,
          {.json = request,
           .command = spec != nullptr ? std::optional(spec->command) : std::nullopt,
           .size = line.size() + 1,
           .otherRole = m_events.contains(connection) || std::ranges::contains(m_casting, &connection)}
      );
    }
    std::string launchToken;
    if (request.is_object()) {
      if (const auto token = request.find("launch_token"); token != request.end()) {
        if (!token->is_string()) {
          return std::string(kMalformed);
        }
        launchToken = token->get<std::string>();
        request.erase(token);
      }
    }
    // Resolve positional action arguments before token cleanup can prune and renumber their workspace inventory.
    auto reply = dispatch(connection, spec, request);
    if (!launchToken.empty()) {
      if (const auto pid = connection.peerPid()) {
        m_server.activation().completeIpcLaunch(launchToken, *pid);
      }
    }
    return reply;
  }

  std::optional<std::string>
  Ipc::dispatch(IpcConnection& connection, const IpcCommandSpec* spec, const nlohmann::json& request) {
    if (spec == nullptr) {
      const std::string* name = commandName(request);
      return name != nullptr ? ipcError("unknown command: " + *name).dump() : std::string(kMalformed);
    }
    switch (spec->execution) {
    case IpcExecution::Reply:
    case IpcExecution::DrawnReply:
    case IpcExecution::SettledReply:
    case IpcExecution::TrackedReply:
      return runToCompletion(connection, *spec, request);
    case IpcExecution::Session:
      return screenCastSession(connection, request);
    case IpcExecution::Stream:
      return m_events.subscribe(connection, request);
    case IpcExecution::Producer:
      break; // handle() gave it to m_liveInputs
    }
    std::unreachable();
  }

  std::optional<std::string>
  Ipc::runToCompletion(IpcConnection& connection, const IpcCommandSpec& spec, const nlohmann::json& request) {
    std::vector<std::string> args;
    if (spec.arguments == IpcArguments::Words) {
      auto requested = requestArgs(request);
      if (!requested) {
        return std::string(kMalformed);
      }
      args = std::move(*requested);
    } else if (spec.arguments == IpcArguments::Refused && request.size() != 1) {
      return ipcError("usage: " + std::string(spec.name)).dump();
    }
    const nlohmann::json reply = handleIpcCommand(m_server, spec.command, {.args = args, .fields = request});
    if (reply.contains("err")) {
      return reply.dump();
    }
    if (spec.execution == IpcExecution::DrawnReply || spec.execution == IpcExecution::SettledReply) {
      m_frameWaits.begin(connection, spec.execution, reply.dump());
      return std::nullopt;
    }
    if (spec.execution == IpcExecution::TrackedReply) {
      // Until we send the ID, the client has no way to confirm or revert.
      connection.trackReply();
      m_startedPreview = {.connection = &connection, .id = m_outputPreview.activeId()};
    }
    return reply.dump();
  }

  std::string Ipc::screenCastSession(const IpcConnection& connection, const nlohmann::json& request) {
    const auto active = request.find("active");
    if (active == request.end() || !active->is_boolean()) {
      return std::string(kMalformed);
    }
    setCasting(connection, active->get<bool>());
    return ipcOk().dump();
  }

  void Ipc::setCasting(const IpcConnection& connection, bool casting) {
    std::erase(m_casting, &connection);
    if (casting) {
      m_casting.push_back(&connection);
    }
    m_server.permissions().setScreenCastActive(!m_casting.empty());
  }

  void Ipc::closed(const IpcConnection& connection) {
    m_liveInputs.forget(connection);
    m_events.forget(connection);
    m_frameWaits.forget(connection);
    if (m_startedPreview && m_startedPreview->connection == &connection) {
      const uint64_t id = std::exchange(m_startedPreview, std::nullopt)->id;
      if (connection.trackedReplyUndelivered() && id == m_outputPreview.activeId()) {
        m_outputPreview.cancel();
      }
    }
    setCasting(connection, false);
  }

} // namespace umbriel
