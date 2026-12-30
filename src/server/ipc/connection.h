#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <wayland-server-core.h>

namespace umbriel {

  class IpcConnection;

  // What connections ask of the owner of the requests.
  struct IpcConnectionHooks {
    // The reply to one request line, or nullopt when the connection was held to get it later.
    std::function<std::optional<std::string>(IpcConnection&, std::string_view line)> request;
    // The deadline of a held connection passed. The owner releases it with a reply.
    std::function<void(IpcConnection&)> holdExpired;
    // The connection is closed and off the list, and is destroyed next. Every reference to it ends here.
    std::function<void(IpcConnection&)> closed;
  };

  // One client of the IPC socket: splits what arrives into request lines, queues what goes out, and enforces the
  // quotas and the deadline. It serves one request and closes unless an owner keeps it open.
  class IpcConnection {
  public:
    using CloseFn = std::function<void(const IpcConnection&)>;

    // Takes ownership of `fd`. `close` destroys the connection it is given; it and the hooks outlive this object.
    IpcConnection(int fd, const IpcConnectionHooks& hooks, const CloseFn& close);
    ~IpcConnection();

    IpcConnection(const IpcConnection&) = delete;
    IpcConnection& operator=(const IpcConnection&) = delete;

    [[nodiscard]] bool listen(wl_event_loop* loop);

    std::optional<pid_t> peerPid() const;
    // More input arrived behind the request being answered.
    bool pipelined() const { return !m_input.empty(); }

    void keepOpen() { m_keepOpen = true; }
    // Close once what is queued went out, and queue no more events.
    void closeAfterReply();
    // Close without a reply when more than `bytes` of input wait, below the limit every connection has.
    void limitInput(size_t bytes) { m_inputLimit = bytes; }
    // Close unless the deadline is moved again first. False when the timer cannot be set.
    [[nodiscard]] bool setDeadline(int ms);
    void clearDeadline();

    // Reads nothing more until release(), which sends the reply, or until `timeoutMs` pass.
    void hold(int timeoutMs);
    void release(std::string reply);

    // Queues one event line. False when the client is too far behind to take it.
    [[nodiscard]] bool pushEvent(std::string_view line);

    // Remember whether the client took the reply to the current request.
    void trackReply() { m_trackedReplyEnd = kReplyNotQueued; }
    bool trackedReplyUndelivered() const { return m_trackedReplyEnd.has_value(); }

  private:
    static constexpr size_t kReplyNotQueued = SIZE_MAX;

    static int onEvent(int fd, uint32_t mask, void* data);
    static int onDeadline(void* data);

    bool process(uint32_t mask);
    bool read();
    bool write();
    void answer(std::string_view line);
    void queueReply(std::string reply);

    const IpcConnectionHooks& m_hooks;
    const CloseFn& m_close;
    int m_fd;
    wl_event_source* m_source = nullptr;
    wl_event_source* m_deadline = nullptr;
    std::string m_input;
    std::string m_output;
    size_t m_written = 0;
    // Where the tracked reply ends in the output, until the client took it.
    std::optional<size_t> m_trackedReplyEnd;
    std::optional<size_t> m_inputLimit;
    bool m_writing = false;
    bool m_keepOpen = false;
    bool m_held = false;
  };

} // namespace umbriel
