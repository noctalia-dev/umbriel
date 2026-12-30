#include "server/ipc.h"

#include "config/config.h"
#include "core/color.h"
#include "core/log.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/activation.h"
#include "server/ipc_commands.h"
#include "server/keyboards.h"
#include "server/server.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("ipc");
    constexpr size_t kMaxRequestSize = 65536;
    // A subscriber that stops reading must not grow the compositor's heap without bound.
    constexpr size_t kMaxOutboundBacklog = 256 * 1024;
    // About one 60 Hz frame, so a brief subscriber pause during a drag stays under kMaxOutboundBacklog.
    constexpr int kSnapshotEventIntervalMs = 16;
    constexpr int kConnectionTimeoutMs = 1000;
    constexpr size_t kMaxAudioRequestSize = 4096;
    constexpr size_t kMaxLiveRequestSize = 4096;
    constexpr int kLiveFreshnessMs = 250;
    constexpr int kAudioFreshnessMs = 250;
    // Long enough for any configured animation to finish; a compositor that never settles still answers.
    constexpr int kFrameWaitTimeoutMs = 30000;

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

    nlohmann::json themeEvent() {
      const auto& current = config();
      const auto& colors = current.colors;
      return nlohmann::json{
          {"event", "theme"},
          {"data",
           {
               {"background", rgbaHex(colors.background)},
               {"text_primary", rgbaHex(colors.textPrimary)},
               {"text_muted", rgbaHex(colors.textMuted)},
               {"accent_primary", rgbaHex(colors.accentPrimary)},
               {"accent_secondary", rgbaHex(colors.accentSecondary)},
               {"warning", rgbaHex(colors.warning)},
               {"error", rgbaHex(colors.error)},
               {"insert_hint", rgbaHex(colors.insertHint)},
               {"backdrop", rgbaHex(colors.backdrop)},
               {"shadow", rgbaHex(colors.shadow)},
               {"border",
                {
                    {"focused", rgbaHex(colors.border.focused)},
                    {"unfocused", rgbaHex(colors.border.unfocused)},
                    {"outer", rgbaHex(colors.border.outer)},
                }},
               {"overview",
                {
                    {"background_tint", rgbaHex(colors.overview.backgroundTint)},
                    {"workspace_background", rgbaHex(colors.overview.workspaceBackground)},
                    {"badge", rgbaHex(colors.overview.badge)},
                    {"shadow", rgbaHex(colors.overview.shadow.value_or(colors.shadow))},
                }},
               {"corner_radius", current.appearance.cornerRadius},
           }},
      };
    }

    nlohmann::json sessionLockEvent(Server& server) {
      return {{"event", "session_lock"}, {"data", IpcCommands::lockSnapshot(server)}};
    }

    nlohmann::json overviewEvent(Server& server) {
      const Overview* overview = server.overview();
      return nlohmann::json{
          {"event", "overview"},
          {"data",
           {{"open", overview != nullptr && overview->interactive()},
            {"mode",
             overview != nullptr && overview->switching()    ? "switcher"
                 : overview != nullptr && overview->spread() ? "spread"
                                                             : "workspaces"}}},
      };
    }

    nlohmann::json keyboardLayoutEvent(Server& server) {
      const auto state = server.keyboards().layoutState();
      if (!state.has_value()) {
        return nlohmann::json{{"event", "keyboard_layout"}, {"data", nullptr}};
      }
      return nlohmann::json{
          {"event", "keyboard_layout"},
          {"data", {{"names", state->names}, {"current_index", state->currentIndex}}},
      };
    }

    nlohmann::json windowsEvent(Server& server) {
      // Reuses the command handler so the event payload can never diverge from
      // what `umbriel windows` reports.
      return nlohmann::json{{"event", "windows"}, {"data", IpcCommands::windows(server, {}).at("ok")}};
    }

    nlohmann::json workspacesEvent(Server& server) {
      // Same reuse as windowsEvent: the event and `umbriel workspaces` are the one payload, including the effective
      // layout mode of every workspace, which no Wayland protocol carries.
      return nlohmann::json{{"event", "workspaces"}, {"data", IpcCommands::workspaces(server, {}).at("ok")}};
    }

    nlohmann::json submapEvent(Server& server) {
      return nlohmann::json{{"event", "submap"}, {"data", IpcCommands::submap(server, {}).at("ok")}};
    }

    nlohmann::json layersEvent(Server& server) {
      return nlohmann::json{{"event", "layers"}, {"data", IpcCommands::layers(server, {}).at("ok")}};
    }

    nlohmann::json outputsEvent(Server& server) {
      return nlohmann::json{{"event", "outputs"}, {"data", IpcCommands::outputs(server, {}).at("ok")}};
    }

    nlohmann::json screenCastEvent(Server& server) {
      const ScreenCastCommand& command = server.permissions().screenCastCommand();
      nlohmann::json data{{"serial", command.serial}};
      switch (command.kind) {
      case ScreenCastCommandKind::Clear:
        data["kind"] = "clear";
        break;
      case ScreenCastCommandKind::SetOutput:
        data["kind"] = "output";
        data["output"] = command.value;
        break;
      case ScreenCastCommandKind::SetWindow:
        data["kind"] = "window";
        data["identifier"] = command.value;
        break;
      case ScreenCastCommandKind::FollowWindow:
        data["kind"] = "follow_window";
        break;
      case ScreenCastCommandKind::FollowOutput:
        data["kind"] = "follow_output";
        break;
      case ScreenCastCommandKind::FollowStop:
        data["kind"] = "follow_stop";
        break;
      }
      return nlohmann::json{{"event", "screencast"}, {"data", std::move(data)}};
    }
  } // namespace

  Ipc::Ipc(Server& server, const std::string& waylandSocketName)
      : m_server(&server), m_outputPreview(server), m_windowsPacer(snapshotPacer(EventWindows, windowsEvent)),
        m_workspacesPacer(snapshotPacer(EventWorkspaces, workspacesEvent)),
        m_layersPacer(snapshotPacer(EventLayers, layersEvent)),
        m_outputsPacer(snapshotPacer(EventOutputs, outputsEvent)) {
    const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    if (runtimeDir == nullptr || runtimeDir[0] == '\0') {
      kLog.error("XDG_RUNTIME_DIR not set, IPC socket disabled");
      return;
    }
    m_socketPath = std::string(runtimeDir) + "/umbriel-" + waylandSocketName + ".sock";

    m_listenFd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (m_listenFd < 0) {
      kLog.error("failed to create IPC socket: {}", strerror(errno));
      return;
    }

    unlink(m_socketPath.c_str());

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (m_socketPath.size() >= sizeof(addr.sun_path)) {
      kLog.error("IPC socket path too long");
      close(m_listenFd);
      m_listenFd = -1;
      return;
    }
    m_socketPath.copy(addr.sun_path, m_socketPath.size());

    if (bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
      kLog.error("failed to bind IPC socket: {}", strerror(errno));
      close(m_listenFd);
      m_listenFd = -1;
      return;
    }

    if (listen(m_listenFd, 4) < 0) {
      kLog.error("failed to listen on IPC socket: {}", strerror(errno));
      close(m_listenFd);
      m_listenFd = -1;
      unlink(m_socketPath.c_str());
      return;
    }

    m_eventSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(server.display()), m_listenFd, WL_EVENT_READABLE, onListenReadable, this
    );
    if (m_eventSource == nullptr) {
      kLog.error("failed to register IPC event source");
      close(m_listenFd);
      m_listenFd = -1;
      unlink(m_socketPath.c_str());
      return;
    }

    kLog.info("IPC listening on {}", m_socketPath);
  }

  Ipc::~Ipc() {
    if (m_eventSource != nullptr) {
      wl_event_source_remove(m_eventSource);
      m_eventSource = nullptr;
    }
    if (m_listenFd >= 0) {
      close(m_listenFd);
      m_listenFd = -1;
    }
    for (const auto& connection : m_connections) {
      closeConnection(*connection);
    }
    m_connections.clear();
    if (!m_socketPath.empty()) {
      unlink(m_socketPath.c_str());
    }
  }

  int Ipc::onListenReadable(int /*fd*/, uint32_t /*mask*/, void* data) {
    static_cast<Ipc*>(data)->acceptConnections();
    return 0;
  }

  void Ipc::dropAudioOwner() {
    m_audio = nullptr;
    m_server->effects().setAudio({});
  }

  void Ipc::forgetLiveProducer(const Output& output) {
    for (const auto& connection : m_connections) {
      if (connection->liveOutput == &output) {
        connection->liveOutput = nullptr;
        return;
      }
    }
  }

  void Ipc::dropLiveOwner(Connection& connection) {
    if (Output* output = std::exchange(connection.liveOutput, nullptr)) {
      m_server->effects().setLiveUniforms(*output, std::nullopt);
    }
  }

  void Ipc::acceptConnections() {
    while (true) {
      const int clientFd = accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (clientFd >= 0) {
        addConnection(clientFd);
        continue;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        kLog.warn("failed to accept IPC connection: {}", strerror(errno));
      }
      return;
    }
  }

  void Ipc::addConnection(int clientFd) {
    auto connection = std::make_unique<Connection>();
    connection->owner = this;
    connection->fd = clientFd;

    wl_event_loop* loop = wl_display_get_event_loop(m_server->display());
    connection->fdSource = wl_event_loop_add_fd(loop, clientFd, WL_EVENT_READABLE, onConnectionEvent, connection.get());
    connection->deadline = wl_event_loop_add_timer(loop, onConnectionTimeout, connection.get());
    if (connection->fdSource == nullptr
        || connection->deadline == nullptr
        || wl_event_source_timer_update(connection->deadline, kConnectionTimeoutMs) < 0) {
      kLog.warn("failed to register IPC connection");
      closeConnection(*connection);
      return;
    }
    m_connections.push_back(std::move(connection));
  }

  int Ipc::onConnectionEvent(int /*fd*/, uint32_t mask, void* data) {
    auto* connection = static_cast<Connection*>(data);
    Ipc* owner = connection->owner;
    if ((mask & WL_EVENT_ERROR) != 0) {
      owner->removeConnection(connection);
      return 0;
    }

    bool keep = true;
    bool mayRead = (mask & (WL_EVENT_READABLE | WL_EVENT_HANGUP)) != 0;
    while (keep) {
      if (!connection->responding) {
        const bool bufferedRequest = connection->input.contains('\n');
        if ((!mayRead && !bufferedRequest) || connection->frameWait != FrameWait::None) {
          break;
        }
        keep = owner->readRequest(*connection);
        mayRead = false;
      }
      if (keep && connection->responding) {
        keep = owner->writeResponse(*connection);
      }
      if (!keep || connection->responding || !connection->input.contains('\n')) {
        break;
      }
    }
    if (!keep) {
      owner->removeConnection(connection);
    }
    return 0;
  }

  bool Ipc::readRequest(Connection& connection) {
    char chunk[4096];
    while (true) {
      if (connection.input.contains('\n')) {
        const size_t newline = connection.input.find('\n');
        const std::string line = connection.input.substr(0, newline);
        connection.input.erase(0, newline + 1);
        if (auto response = handleRequest(connection, line)) {
          prepareResponse(connection, std::move(*response));
        }
        return true;
      }
      const ssize_t size = recv(connection.fd, chunk, sizeof(chunk), 0);
      if (size > 0) {
        connection.input.append(chunk, static_cast<size_t>(size));
        if ((&connection == m_audio && connection.input.size() > kMaxAudioRequestSize)
            || (connection.liveOutput != nullptr && connection.input.size() > kMaxLiveRequestSize)) {
          return false;
        }
        if (connection.input.size() > kMaxRequestSize) {
          // Close after the error even when subscribed, or input would keep growing.
          connection.input.clear();
          connection.subscribedEvents = 0;
          prepareResponse(connection, R"({"err":"request too long"})");
          return true;
        }
        continue;
      }
      if (size == 0) {
        if (connection.input.empty()) {
          return false;
        }
        const std::string line = std::move(connection.input);
        connection.input.clear();
        if (auto response = handleRequest(connection, line)) {
          prepareResponse(connection, std::move(*response));
        }
        return true;
      }
      if (errno == EINTR) {
        continue;
      }
      return errno == EAGAIN || errno == EWOULDBLOCK;
    }
  }

  void Ipc::prepareResponse(Connection& connection, std::string response) {
    // A command may have broadcast an event into output already; keep it ahead of the reply.
    if (connection.responding) {
      connection.output += response;
    } else {
      connection.output = std::move(response);
      connection.writeOffset = 0;
    }
    connection.output += '\n';
    connection.responding = true;
    if (connection.previewId != 0) {
      // A subscriber may queue more events behind this reply before it drains.
      connection.previewReplyEnd = connection.output.size();
    }
  }

  bool Ipc::writeResponse(Connection& connection) {
    while (connection.writeOffset < connection.output.size()) {
      const ssize_t size = send(
          connection.fd, connection.output.data() + connection.writeOffset,
          connection.output.size() - connection.writeOffset, MSG_NOSIGNAL
      );
      if (size > 0) {
        connection.writeOffset += static_cast<size_t>(size);
        if (connection.previewId != 0 && connection.writeOffset >= connection.previewReplyEnd) {
          connection.previewId = 0;
        }
        continue;
      }
      if (size < 0 && errno == EINTR) {
        continue;
      }
      if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return wl_event_source_fd_update(connection.fdSource, WL_EVENT_WRITABLE) >= 0;
      }
      return false;
    }
    if (connection.subscribedEvents != 0 || &connection == m_audio || connection.liveOutput != nullptr) {
      connection.output.clear();
      connection.writeOffset = 0;
      connection.responding = false;
      return wl_event_source_fd_update(connection.fdSource, WL_EVENT_READABLE) >= 0;
    }
    return false;
  }

  int Ipc::onConnectionTimeout(void* data) {
    auto* connection = static_cast<Connection*>(data);
    if (connection->frameWait != FrameWait::None) {
      const std::string what = connection->frameWait == FrameWait::Settled ? "not settled" : "no frame drawn";
      connection->owner->finishFrameWait(
          *connection,
          nlohmann::json{{"err", what + " within " + std::to_string(kFrameWaitTimeoutMs / 1000) + "s"}}.dump()
      );
      return 0;
    }
    connection->owner->removeConnection(connection);
    return 0;
  }

  void Ipc::beginFrameWait(Connection& connection, FrameWait wait, std::string reply) {
    connection.frameWait = wait;
    connection.waitReply = std::move(reply);
    connection.waitOutputs.clear();
    // Nothing more is read from a waiting connection, and a client that half-closes must not end the wait.
    wl_event_source_fd_update(connection.fdSource, 0);
    if (connection.deadline != nullptr) {
      wl_event_source_timer_update(connection.deadline, kFrameWaitTimeoutMs);
    }
    for (const auto& output : m_server->outputs().all()) {
      if (output->wlr()->enabled) {
        connection.waitOutputs.emplace_back(output->wlr()->name);
        // An idle output draws no frame on its own, and the reply waits for one from each.
        wlr_output_schedule_frame(output->wlr());
      }
    }
    if (connection.waitOutputs.empty() && (wait == FrameWait::Drawn || m_server->settled())) {
      finishFrameWait(connection, std::move(connection.waitReply));
    }
  }

  void Ipc::finishFrameWait(Connection& connection, std::string response) {
    connection.frameWait = FrameWait::None;
    connection.waitOutputs.clear();
    connection.waitReply.clear();
    prepareResponse(connection, std::move(response));
    // Callers may still hold the connection, so a failed update is left to the deadline to clean up.
    static_cast<void>(wl_event_source_fd_update(connection.fdSource, WL_EVENT_WRITABLE));
  }

  void Ipc::notifyOutputFrame(const Output& output) {
    std::vector<Connection*> ready;
    std::vector<Connection*> stuck;
    for (const auto& connection : m_connections) {
      if (connection->frameWait == FrameWait::None) {
        continue;
      }
      // Outputs destroyed during the wait never draw again.
      std::erase_if(connection->waitOutputs, [this, &output](const std::string& name) {
        return name == output.wlr()->name
            || std::ranges::none_of(m_server->outputs().all(), [&name](const auto& candidate) {
                 return candidate->wlr()->enabled && name == candidate->wlr()->name;
               });
      });
#ifdef UMBRIEL_HARNESS
      // A frozen animation never ends, so the wait would only time out.
      if (connection->frameWait == FrameWait::Settled
          && m_server->animations().frozen()
          && m_server->animations().active()) {
        stuck.push_back(connection.get());
        continue;
      }
#endif
      if (connection->waitOutputs.empty() && (connection->frameWait == FrameWait::Drawn || m_server->settled())) {
        ready.push_back(connection.get());
      }
    }
    for (Connection* connection : ready) {
      finishFrameWait(*connection, std::move(connection->waitReply));
    }
    for (Connection* connection : stuck) {
      finishFrameWait(
          *connection, R"({"err":"an animation is running on the frozen animation clock; clock-advance past it first"})"
      );
    }
  }

  void Ipc::notifyWindowCommitted() {
    const bool settleWaiting = std::ranges::any_of(m_connections, [](const auto& connection) {
      return connection->frameWait == FrameWait::Settled;
    });
    if (!settleWaiting) {
      return;
    }
    // A window off screen draws nothing when it commits, so ask for the frame that checks the wait again.
    for (const auto& output : m_server->outputs().all()) {
      if (output->wlr()->enabled) {
        wlr_output_schedule_frame(output->wlr());
      }
    }
  }

  void Ipc::removeConnection(Connection* connection) {
    const auto entry = std::ranges::find_if(m_connections, [connection](const auto& candidate) {
      return candidate.get() == connection;
    });
    if (entry == m_connections.end()) {
      return;
    }
    if (connection == m_audio) {
      dropAudioOwner();
    }
    dropLiveOwner(*connection);
    const uint64_t undelivered = connection->previewId;
    closeConnection(**entry);
    m_connections.erase(entry);
    if (undelivered != 0 && undelivered == m_outputPreview.activeId()) {
      m_outputPreview.cancel();
    }
    refreshScreenCastActive();
  }

  void Ipc::refreshScreenCastActive() {
    m_server->permissions().setScreenCastActive(std::ranges::any_of(m_connections, [](const auto& connection) {
      return connection->screenCastActive;
    }));
  }

  void Ipc::closeConnection(Connection& connection) {
    if (connection.fdSource != nullptr) {
      wl_event_source_remove(connection.fdSource);
      connection.fdSource = nullptr;
    }
    if (connection.deadline != nullptr) {
      wl_event_source_remove(connection.deadline);
      connection.deadline = nullptr;
    }
    if (connection.fd >= 0) {
      close(connection.fd);
      connection.fd = -1;
    }
  }

  std::optional<std::string> Ipc::handleRequest(Connection& connection, std::string_view line) {
    auto req = nlohmann::json::parse(line, nullptr, false);
    if (&connection == m_audio
        || connection.liveOutput != nullptr
        || (req.is_object()
            && req.contains("cmd")
            && (req["cmd"] == "effect-audio" || req["cmd"] == "effect-uniforms"))) {
      return dispatchRequest(connection, req, line.size() + 1);
    }
    std::string launchToken;
    if (req.is_object()) {
      if (const auto token = req.find("launch_token"); token != req.end()) {
        if (!token->is_string()) {
          return R"({"err":"malformed request"})";
        }
        launchToken = token->get<std::string>();
        req.erase(token);
      }
    }
    // Resolve positional action arguments before token cleanup can prune and renumber their workspace inventory.
    auto response = dispatchRequest(connection, req, line.size() + 1);
    if (!launchToken.empty()) {
      ucred credentials{};
      socklen_t length = sizeof(credentials);
      if (getsockopt(connection.fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0) {
        m_server->activation().completeIpcLaunch(launchToken, credentials.pid);
      }
    }
    return response;
  }

  std::optional<std::string>
  Ipc::dispatchRequest(Connection& connection, const nlohmann::json& req, size_t requestSize) {
    if (connection.liveOutput != nullptr
        || (req.is_object() && req.contains("cmd") && req["cmd"] == "effect-uniforms")) {
      const auto snapshot = IpcCommands::parseLiveEffectUniforms(req);
      if (requestSize > kMaxLiveRequestSize) {
        return R"({"err":"live effect request too long"})";
      }
      if (!snapshot) {
        return R"({"err":"malformed live effect request"})";
      }
      if (connection.liveOutput != nullptr && snapshot->output != connection.liveOutput->wlr()->name) {
        return R"({"err":"live effect producer cannot change outputs"})";
      }
      if (!connection.input.empty()
          || connection.subscribedEvents != 0
          || connection.screenCastActive
          || &connection == m_audio) {
        return R"({"err":"live effect input not allowed on this connection"})";
      }
      if (m_server->lock().active() || !outputFrameAllowed(m_server->stopping(), m_server->session())) {
        return R"({"err":"live effect input unavailable while locked or inactive"})";
      }
      Output* target = nullptr;
      for (const auto& output : m_server->outputs().all()) {
        if (output->wlr()->name != nullptr && snapshot->output == output->wlr()->name && output->wlr()->enabled) {
          target = output.get();
          break;
        }
      }
      if (target == nullptr) {
        return R"({"err":"unknown or disabled output"})";
      }
      if (connection.liveOutput == nullptr
          && std::ranges::any_of(m_connections, [target](const auto& peer) { return peer->liveOutput == target; })) {
        return R"({"err":"live effect input already owned"})";
      }
      connection.liveOutput = target;
      if (wl_event_source_timer_update(connection.deadline, kLiveFreshnessMs) < 0) {
        dropLiveOwner(connection);
        return R"({"err":"live effect input deadline failed"})";
      }
      m_server->effects().setLiveUniforms(*target, snapshot);
      return R"({"ok":true})";
    }
    if (&connection == m_audio || (req.is_object() && req.contains("cmd") && req["cmd"] == "effect-audio")) {
      const auto audio = IpcCommands::parseAudioSpectrum(req);
      const char* error = nullptr;
      if (!audio) {
        error = R"({"err":"malformed audio request"})";
      } else if (requestSize > kMaxAudioRequestSize) {
        error = R"({"err":"audio request too long"})";
      } else if (!connection.input.empty()) {
        error = R"({"err":"audio request sent before the previous reply"})";
      } else if (connection.subscribedEvents != 0 || connection.screenCastActive) {
        error = R"({"err":"audio not allowed on this connection"})";
      } else if (m_server->lock().active() || !outputFrameAllowed(m_server->stopping(), m_server->session())) {
        error = R"({"err":"audio unavailable while the session is locked or inactive"})";
      }
      if (error != nullptr) {
        if (&connection == m_audio) {
          // writeResponse keeps only the owner open, so dropping ownership closes this connection after the reply.
          dropAudioOwner();
        }
        return error;
      }
      if (m_audio != nullptr && m_audio != &connection) {
        return R"({"err":"audio producer already connected"})";
      }
      m_audio = &connection;
      m_server->effects().setAudio(*audio);
      if (wl_event_source_timer_update(connection.deadline, kAudioFreshnessMs) < 0) {
        dropAudioOwner();
        return R"({"err":"audio feed could not start"})";
      }
      return R"({"ok":true})";
    }
    if (req.is_discarded() || !req.is_object() || !req.contains("cmd") || !req["cmd"].is_string()) {
      return R"({"err":"malformed request"})";
    }
    const std::string cmd = req["cmd"].get<std::string>();
    if (cmd == "lock" && req.size() != 1) {
      return R"({"err":"usage: lock"})";
    }
    if (cmd == "screencast-session") {
      const auto active = req.find("active");
      if (active == req.end() || !active->is_boolean()) {
        return R"({"err":"malformed request"})";
      }
      connection.screenCastActive = active->get<bool>();
      refreshScreenCastActive();
      return R"({"ok":null})";
    }
    if (cmd == "action") {
      return IpcCommands::action(*m_server, req).dump();
    }
    if (cmd == "actions") {
      return IpcCommands::actions().dump();
    }
    if (cmd == "output-preview") {
      auto reply = m_outputPreview.start(req);
      if (reply.contains("ok")) {
        // Until we send the ID, the client has no way to confirm or revert.
        connection.previewId = m_outputPreview.activeId();
      }
      return reply.dump();
    }
    if (cmd == "output-confirm" || cmd == "output-revert") {
      return m_outputPreview.finish(req, cmd == "output-confirm").dump();
    }
    if (cmd == "config-overrides") {
      return IpcCommands::configOverrides(*m_server, req).dump();
    }
    if (cmd == "subscribe") {
      if (!req.contains("events") || !req["events"].is_array() || req["events"].empty()) {
        return R"({"err":"malformed request"})";
      }
      uint16_t requested = 0;
      for (const auto& event : req["events"]) {
        if (!event.is_string()) {
          return R"({"err":"malformed request"})";
        }
        const auto& name = event.get_ref<const std::string&>();
        bool matched = false;
        for (size_t bit = 0; bit < Ipc::kEventCount; ++bit) {
          if (name == Ipc::kEventNames[bit]) {
            requested |= static_cast<uint16_t>(1U << bit);
            matched = true;
            break;
          }
        }
        if (!matched) {
          return nlohmann::json{{"err", "unknown subscription event: " + name}}.dump();
        }
      }
      connection.subscribedEvents |= requested;
      if (connection.deadline != nullptr) {
        wl_event_source_remove(connection.deadline);
        connection.deadline = nullptr;
      }
      // Initial-state lines in a fixed order; prepareResponse appends the final newline.
      std::string response;
      auto append = [&response](const nlohmann::json& event) {
        if (!response.empty()) {
          response += '\n';
        }
        response += event.dump();
      };
      // A change waiting for its pacing interval makes this snapshot newer than the cache. If that change is undone
      // before the interval ends, the emission would match the cache, so forget it to reach this subscriber.
      auto appendPaced = [this, &append](uint16_t event, const nlohmann::json& snapshot) {
        append(snapshot);
        if (std::string& last = lastBroadcast(event); last != snapshot.dump() + '\n') {
          last.clear();
        }
      };
      if ((requested & Ipc::EventTheme) != 0) {
        append(themeEvent());
      }
      if ((requested & Ipc::EventOverview) != 0) {
        append(overviewEvent(*m_server));
      }
      if ((requested & Ipc::EventKeyboardLayout) != 0) {
        append(keyboardLayoutEvent(*m_server));
      }
      if ((requested & Ipc::EventWindows) != 0) {
        appendPaced(Ipc::EventWindows, windowsEvent(*m_server));
      }
      if ((requested & Ipc::EventWorkspaces) != 0) {
        appendPaced(Ipc::EventWorkspaces, workspacesEvent(*m_server));
      }
      if ((requested & Ipc::EventSubmap) != 0) {
        append(submapEvent(*m_server));
      }
      if ((requested & Ipc::EventScreenCast) != 0) {
        append(screenCastEvent(*m_server));
      }
      if ((requested & Ipc::EventLayers) != 0) {
        appendPaced(Ipc::EventLayers, layersEvent(*m_server));
      }
      if ((requested & Ipc::EventOutputs) != 0) {
        appendPaced(Ipc::EventOutputs, outputsEvent(*m_server));
      }
      if ((requested & Ipc::EventSessionLock) != 0) {
        append(sessionLockEvent(*m_server));
      }
      return response;
    }
#ifdef UMBRIEL_HARNESS
    if (cmd == "settle") {
      beginFrameWait(connection, FrameWait::Settled, IpcCommands::settle(*m_server, {}).dump());
      return std::nullopt;
    }
    if (cmd == "clock-advance") {
      const auto args = requestArgs(req);
      if (!args) {
        return R"({"err":"malformed request"})";
      }
      if (args->size() != 1) {
        return R"({"err":"usage: clock-advance <ms>"})";
      }
      const std::string& arg = args->front();
      uint64_t ms = 0;
      const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), ms);
      if (error != std::errc{} || end != arg.data() + arg.size() || ms == 0) {
        return nlohmann::json{{"err", "clock-advance needs a positive number of milliseconds, got '" + arg + "'"}}
            .dump();
      }
      if (!m_server->animations().advance(ms)) {
        return R"({"err":"the animation clock is not frozen"})";
      }
      beginFrameWait(connection, FrameWait::Drawn, IpcCommands::clockAdvance(*m_server, *args).dump());
      return std::nullopt;
    }
    if (cmd == "blur-composite-split") {
      const auto args = requestArgs(req);
      if (!args) {
        return R"({"err":"malformed request"})";
      }
      nlohmann::json reply = IpcCommands::blurCompositeSplit(*m_server, *args);
      if (reply.contains("err")) {
        return reply.dump();
      }
      // A frozen animation still holds its frame, so a check can compare both composites at one instant.
      beginFrameWait(connection, FrameWait::Drawn, reply.dump());
      return std::nullopt;
    }
#endif
    const IpcCommandSpec* spec = findIpcCommand(cmd);
    if (spec == nullptr) {
      return nlohmann::json{{"err", "unknown command: " + cmd}}.dump();
    }
    std::vector<std::string> args;
    if (spec->takesArgs) {
      auto requested = requestArgs(req);
      if (!requested) {
        return R"({"err":"malformed request"})";
      }
      args = std::move(*requested);
    }
    return spec->handle(*m_server, args).dump();
  }

  EventPacer Ipc::snapshotPacer(uint16_t event, nlohmann::json (*buildEvent)(Server&)) {
    return {wl_display_get_event_loop(m_server->display()), kSnapshotEventIntervalMs, [this, event, buildEvent] {
              // A later subscriber still gets a fresh snapshot: subscribe clears lastBroadcast when it differs.
              if (std::ranges::none_of(m_connections, [event](const auto& c) {
                    return (c->subscribedEvents & event) != 0;
                  })) {
                return;
              }
              broadcastEvent(event, buildEvent(*m_server));
            }};
  }

#ifdef UMBRIEL_HARNESS
  void Ipc::setEventPacingHeld(bool held) {
    for (EventPacer* pacer : {&m_windowsPacer, &m_workspacesPacer, &m_layersPacer, &m_outputsPacer}) {
      pacer->setIntervalHeld(held);
    }
  }
#endif

  std::string& Ipc::lastBroadcast(uint16_t event) {
    return m_lastBroadcast.at(static_cast<size_t>(std::countr_zero(event)));
  }

  void Ipc::broadcastEvent(uint16_t event, const nlohmann::json& payload) {
    std::string update = payload.dump() + '\n';
    // Pacing bounds how often a family is rebuilt; this bounds what leaves the compositor. An arrange that ends
    // where it started, or a window field the payload does not carry, produces the same bytes as last time and is
    // dropped here instead of waking every subscriber's JSON parser.
    std::string& last = lastBroadcast(event);
    if (last == update) {
      return;
    }
    last = update;
    std::vector<Connection*> evicted;
    for (const auto& connection : m_connections) {
      if ((connection->subscribedEvents & event) == 0) {
        continue;
      }
      if (connection->responding) {
        // output keeps everything written so far; only the undrained tail counts against the cap.
        const size_t backlog = connection->output.size() - connection->writeOffset;
        if (backlog + update.size() > kMaxOutboundBacklog) {
          kLog.warn("subscriber fd {} is not draining ({} bytes queued), disconnecting", connection->fd, backlog);
          evicted.push_back(connection.get());
          continue;
        }
        connection->output += update;
      } else {
        connection->output = update;
        connection->writeOffset = 0;
        connection->responding = true;
      }
      wl_event_source_fd_update(connection->fdSource, WL_EVENT_READABLE | WL_EVENT_WRITABLE);
    }
    for (Connection* connection : evicted) {
      removeConnection(connection);
    }
  }

  void Ipc::notifyThemeChanged() { broadcastEvent(EventTheme, themeEvent()); }

  void Ipc::notifyOverviewChanged() { broadcastEvent(EventOverview, overviewEvent(*m_server)); }

  void Ipc::notifySessionLockChanged() { broadcastEvent(EventSessionLock, sessionLockEvent(*m_server)); }

  void Ipc::notifyKeyboardLayoutChanged() { broadcastEvent(EventKeyboardLayout, keyboardLayoutEvent(*m_server)); }

  void Ipc::notifySubmapChanged() { broadcastEvent(EventSubmap, submapEvent(*m_server)); }

  void Ipc::notifyScreenCastChanged() { broadcastEvent(EventScreenCast, screenCastEvent(*m_server)); }

} // namespace umbriel
