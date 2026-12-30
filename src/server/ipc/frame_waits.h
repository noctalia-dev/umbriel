#pragma once

#include "core/ipc_commands.h"

#include <functional>
#include <string>
#include <vector>

namespace umbriel {

  class IpcConnection;
  class Output;
  class OutputTopology;

  // Replies held until every output has drawn a frame, and for a settled reply until the session has settled as well.
  class IpcFrameWaits {
  public:
    struct Hooks {
      std::function<bool()> settled;
      // An animation is running on a frozen clock, so the session never settles.
      std::function<bool()> stalled;
    };

    IpcFrameWaits(const OutputTopology& topology, Hooks hooks);

    // Holds the connection. `execution` is DrawnReply or SettledReply.
    void begin(IpcConnection& connection, IpcExecution execution, std::string reply);
    // Answers a wait that ran out of time.
    void expire(IpcConnection& connection);
    void forget(const IpcConnection& connection);

    // End of an output frame.
    void outputDrew(const Output& output);
    // A window off screen draws no frame when it commits its configure, so while a reply waits for the session to
    // settle, this asks every output for the frame that checks it again.
    void windowCommitted();

  private:
    struct Wait {
      IpcConnection* connection;
      IpcExecution execution;
      // Outputs that have not drawn since the wait began.
      std::vector<std::string> outputs;
      std::string reply;
    };

    bool done(const Wait& wait) const;

    const OutputTopology& m_topology;
    Hooks m_hooks;
    std::vector<Wait> m_waits;
  };

} // namespace umbriel
