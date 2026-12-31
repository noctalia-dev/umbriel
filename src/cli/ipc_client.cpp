#include "cli/ipc_client.h"

#include "cli/ipc_print.h"
#include "config/action_parse.h"
#include "config/action_request.h"
#include "core/ipc_commands.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    // A bound on the whole exchange; nullopt waits as long as the call takes, as the event stream needs.
    using Deadline = std::optional<std::chrono::steady_clock::time_point>;

    // Completion runs on every TAB, so it asks for silence where a human-facing command reports why it failed.
    enum class Report { Errors, Silent };

    std::string resolveSocketPath() {
      if (const char* sock = std::getenv("UMBRIEL_SOCKET"); sock != nullptr && sock[0] != '\0') {
        return sock;
      }
      const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
      const char* waylandDisplay = std::getenv("WAYLAND_DISPLAY");
      if (runtimeDir != nullptr && runtimeDir[0] != '\0' && waylandDisplay != nullptr && waylandDisplay[0] != '\0') {
        return std::string(runtimeDir) + "/umbriel-" + waylandDisplay + ".sock";
      }
      return {};
    }

    // Milliseconds left until `deadline`, rounded up so a sub-millisecond remainder still waits. A spent deadline is 0;
    // no deadline waits as long as the call takes.
    int remainingMs(Deadline deadline) {
      if (!deadline) {
        return -1;
      }
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(*deadline - std::chrono::steady_clock::now());
      return left.count() > 0 ? static_cast<int>(left.count()) : 0;
    }

    // Arms `option` with what `deadline` has left. False once it is spent, because a zero timeval means no timeout.
    bool setTimeout(int fd, int option, Deadline deadline) {
      const int remaining = remainingMs(deadline);
      if (remaining < 0) {
        return true;
      }
      if (remaining == 0) {
        return false;
      }
      // A sub-second budget needs the microsecond field; the second field alone would round it to nothing.
      timeval tv{};
      tv.tv_sec = remaining / 1000;
      tv.tv_usec = (remaining % 1000) * 1000;
      return setsockopt(fd, SOL_SOCKET, option, &tv, sizeof(tv)) == 0;
    }

    // The one connect path. `deadline` bounds the connect and `report` decides whether a failure is narrated.
    int connectToCompositor(Deadline deadline, Report report) {
      const bool narrate = report == Report::Errors;
      if (remainingMs(deadline) == 0) {
        return -1;
      }

      const std::string socketPath = resolveSocketPath();
      if (socketPath.empty()) {
        if (narrate) {
          std::println(stderr, "error: cannot find umbriel socket (is the compositor running?)");
        }
        return -1;
      }

      const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      if (fd < 0) {
        if (narrate) {
          std::println(stderr, "error: failed to create socket");
        }
        return -1;
      }

      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      if (socketPath.size() >= sizeof(addr.sun_path)) {
        if (narrate) {
          std::println(stderr, "error: socket path too long");
        }
        close(fd);
        return -1;
      }
      socketPath.copy(addr.sun_path, socketPath.size());

      // A blocking connect waits while the compositor's accept queue is full; the send timeout bounds that wait.
      if (!setTimeout(fd, SO_SNDTIMEO, deadline) || connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (narrate) {
          std::println(stderr, "error: cannot connect to umbriel socket (is the compositor running?)");
        }
        close(fd);
        return -1;
      }
      return fd;
    }

    bool sendAll(int fd, std::string_view payload, Deadline deadline, Report report) {
      if (!setTimeout(fd, SO_SNDTIMEO, deadline)) {
        return false;
      }
      size_t sent = 0;
      while (sent < payload.size()) {
        const ssize_t written = send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
        if (written <= 0) {
          if (report == Report::Errors) {
            std::println(stderr, "error: failed to send request");
          }
          return false;
        }
        sent += static_cast<size_t>(written);
      }
      return true;
    }

    // Replies and events are one JSON line each. The cap only keeps a peer from growing the buffer without bound.
    constexpr size_t kMaxLineSize = 1U << 20;

    enum class LineError {
      Ended, // the peer closed without a terminated line, or the deadline passed
      TooLong,
    };

    // Splits what the compositor sends into lines. The cap bounds one line, so a stream may run as long as it likes.
    class LineReader {
    public:
      explicit LineReader(int fd) : m_fd(fd) {}

      // The next line without its terminator. A timeout covers a single `recv`, so a peer that trickles a line is
      // re-armed against the same deadline.
      std::expected<std::string, LineError> next(Deadline deadline) {
        char chunk[4096];
        while (true) {
          const size_t newline = m_buffer.find('\n', m_scanned);
          if (std::min(newline, m_buffer.size()) > kMaxLineSize) {
            return std::unexpected(LineError::TooLong);
          }
          if (newline != std::string::npos) {
            std::string line = m_buffer.substr(0, newline);
            m_buffer.erase(0, newline + 1);
            m_scanned = 0;
            return line;
          }
          m_scanned = m_buffer.size();
          if (!setTimeout(m_fd, SO_RCVTIMEO, deadline)) {
            return std::unexpected(LineError::Ended);
          }
          const ssize_t received = recv(m_fd, chunk, sizeof(chunk), 0);
          if (received <= 0) {
            return std::unexpected(LineError::Ended);
          }
          m_buffer.append(chunk, static_cast<size_t>(received));
        }
      }

    private:
      int m_fd;
      std::string m_buffer;
      // Bytes of the buffer known to hold no newline.
      size_t m_scanned = 0;
    };

    std::string requestPayload(nlohmann::json request) {
      if (const char* token = std::getenv("UMBRIEL_LAUNCH_TOKEN"); token != nullptr && token[0] != '\0') {
        request["launch_token"] = token;
      }
      return request.dump() + "\n";
    }

    // Sends one request on one connection and returns its reply line: the path every command shares.
    std::optional<std::string> requestLine(std::string_view payload, Deadline deadline, Report report) {
      const int fd = connectToCompositor(deadline, report);
      if (fd < 0) {
        return std::nullopt;
      }
      const bool sent = sendAll(fd, payload, deadline, report);
      if (!sent) {
        close(fd);
        return std::nullopt;
      }
      auto line = LineReader(fd).next(deadline);
      close(fd);
      if (!line) {
        if (report == Report::Errors) {
          std::println(stderr, "error: malformed response");
        }
        return std::nullopt;
      }
      return std::move(*line);
    }

    // The `ok` value of a reply, or nullopt when the peer refused the request or answered with anything else.
    std::optional<nlohmann::json> requestOk(std::string_view payload, Deadline deadline, Report report) {
      const std::optional<std::string> line = requestLine(payload, deadline, report);
      if (!line) {
        return std::nullopt;
      }
      const nlohmann::json resp = nlohmann::json::parse(*line, nullptr, false);
      if (resp.is_discarded() || !resp.is_object()) {
        if (report == Report::Errors) {
          std::println(stderr, "error: malformed response");
        }
        return std::nullopt;
      }
      if (resp.contains("err")) {
        if (report == Report::Errors) {
          std::println(stderr, "error: {}", resp["err"].get<std::string>());
        }
        return std::nullopt;
      }
      if (!resp.contains("ok")) {
        if (report == Report::Errors) {
          std::println(stderr, "error: malformed response");
        }
        return std::nullopt;
      }
      // nlohmann 3.12 answers both optional<json>'s converting constructor and json's conversion operator, so the
      // implicit conversion is ambiguous; in_place names the one constructor meant.
      return std::optional<nlohmann::json>{std::in_place, resp["ok"]};
    }

    // Prints one reply: the `ok` value as JSON, through `printHuman`, or nothing.
    int exchange(const nlohmann::json& request, int replyTimeoutSec, IpcReplyPrinter printHuman, bool json) {
      // One deadline for the whole exchange, so a stalled compositor cannot hold the command past its limit.
      const Deadline deadline = std::chrono::steady_clock::now() + std::chrono::seconds(replyTimeoutSec);
      const std::optional<nlohmann::json> ok = requestOk(requestPayload(request), deadline, Report::Errors);
      if (!ok) {
        return EXIT_FAILURE;
      }
      if (json) {
        std::println("{}", ok->dump());
      } else if (printHuman != nullptr) {
        printHuman(*ok);
      }
      return EXIT_SUCCESS;
    }
  } // namespace

  int runIpcCommand(const IpcCommandSpec& spec, std::span<const std::string> args, bool json) {
    nlohmann::json req;
    req["cmd"] = spec.name;
    if (spec.arguments == IpcArguments::Words) {
      nlohmann::json array = nlohmann::json::array();
      for (const auto& arg : args) {
        array.push_back(arg);
      }
      req["args"] = std::move(array);
    }
    return exchange(req, spec.replyTimeoutSec, ipcReplyPrinter(spec.command), json);
  }

  int runIpcAction(std::span<const std::string> words, bool json) {
    Keybind bind;
    const auto parsed = parseActionWords(words, bind);
    if (parsed.spec == nullptr) {
      std::println(stderr, "error: unknown action: {}", words.empty() ? std::string{} : words.front());
      return EXIT_FAILURE;
    }
    if (!parsed) {
      std::println(stderr, "error: invalid arguments for {}; usage: {}", parsed.spec->name, parsed.spec->usage());
      return EXIT_FAILURE;
    }
    // The compositor has its own working directory.
    if (auto* screenshot = std::get_if<ScreenshotArg>(&bind.payload)) {
      for (auto& given : screenshot->options) {
        if (given.option == ScreenshotOption::Directory && !given.value.starts_with("~/")) {
          given.value = std::filesystem::absolute(given.value).lexically_normal().string();
        }
      }
    }
    return exchange(actionRequest(bind), 2, nullptr, json);
  }

  int runIpcSubscribe(const std::vector<std::string>& events) {
    const int fd = connectToCompositor(std::nullopt, Report::Errors);
    if (fd < 0) {
      return EXIT_FAILURE;
    }

    nlohmann::json req;
    req["cmd"] = ipcCommandSpec(IpcCommand::Subscribe).name;
    req["events"] = events;
    if (!sendAll(fd, requestPayload(std::move(req)), std::nullopt, Report::Errors)) {
      close(fd);
      return EXIT_FAILURE;
    }

    // Deliberately no SO_RCVTIMEO: a stream is idle exactly as often as the compositor is. Lines are relayed
    // unparsed, except the first, which is the rejection when a subscription name is unknown - the compositor
    // answers that and closes, so no event can be mistaken for it.
    LineReader reader(fd);
    bool sawLine = false;
    auto line = reader.next(std::nullopt);
    for (; line; line = reader.next(std::nullopt)) {
      if (!sawLine) {
        sawLine = true;
        const auto parsed = nlohmann::json::parse(*line, nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object() && parsed.contains("err")) {
          std::println(stderr, "error: {}", parsed["err"].get<std::string>());
          close(fd);
          return EXIT_FAILURE;
        }
      }
      std::println("{}", *line);
      // Line-buffered by hand: a bar reading this pipe must see an event when it happens, and a closed reader
      // ends the stream instead of filling a buffer nobody drains.
      if (std::fflush(stdout) != 0) {
        close(fd);
        return EXIT_FAILURE;
      }
    }
    close(fd);

    if (line.error() == LineError::TooLong) {
      std::println(stderr, "error: the compositor sent an oversized event");
      return EXIT_FAILURE;
    }
    if (!sawLine) {
      std::println(stderr, "error: compositor closed the stream without sending anything");
      return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
  }

  std::optional<nlohmann::json> queryIpcJson(IpcCommand command, std::chrono::steady_clock::time_point deadline) {
    // Silent and bounded end to end: completion degrades to the compiled-in vocabulary rather than print or block.
    nlohmann::json request;
    request["cmd"] = ipcCommandSpec(command).name;
    return requestOk(request.dump() + "\n", deadline, Report::Silent);
  }

} // namespace umbriel
