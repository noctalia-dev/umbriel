#pragma once

#include "core/state_events.h"
#include "server/ipc/frame_waits.h"
#include "server/ipc/live_effect_inputs.h"
#include "server/ipc/subscriptions.h"
#include "server/ipc/transport.h"
#include "server/output_preview.h"

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class Server;

  // The compositor's IPC endpoint: recognizes each request, runs it or hands its connection to the owner of what it
  // becomes, and ends every one of those roles when the connection closes.
  class Ipc {
  public:
    Ipc(Server& server, const std::string& waylandSocketName);

    Ipc(const Ipc&) = delete;
    Ipc& operator=(const Ipc&) = delete;

    IpcSubscriptions& events() { return m_events; }
    // Tells subscribers and frame waits about state an owner reported.
    void stateChanged(StateEvent what);
    IpcFrameWaits& frameWaits() { return m_frameWaits; }
    LiveEffectInputs& liveInputs() { return m_liveInputs; }
    OutputPreview& outputPreview() { return m_outputPreview; }

  private:
    // The preview a connection started but may not have read the ID of yet.
    struct StartedPreview {
      const IpcConnection* connection;
      uint64_t id;
    };

    std::optional<std::string> handle(IpcConnection& connection, std::string_view line);
    std::optional<std::string>
    dispatch(IpcConnection& connection, const IpcCommandSpec* spec, const nlohmann::json& request);
    std::optional<std::string>
    runToCompletion(IpcConnection& connection, const IpcCommandSpec& spec, const nlohmann::json& request);
    std::string screenCastSession(const IpcConnection& connection, const nlohmann::json& request);
    void setCasting(const IpcConnection& connection, bool casting);
    void closed(const IpcConnection& connection);

    Server& m_server;
    OutputPreview m_outputPreview;
    IpcSubscriptions m_events;
    IpcFrameWaits m_frameWaits;
    LiveEffectInputs m_liveInputs;
    std::vector<const IpcConnection*> m_casting;
    std::optional<StartedPreview> m_startedPreview;
    // Last, so its connections go before what refers to them.
    IpcTransport m_transport;
  };

} // namespace umbriel
