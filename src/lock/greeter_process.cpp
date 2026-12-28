#include "lock/greeter_process.h"

#include "core/fdlimit.h"
#include "core/log.h"
#include "core/process.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("lock");
    constexpr auto kLoginSocket = "POLLEN_LOGIN_SOCKET";
    constexpr int kBindDeadlineMs = 1000;
    constexpr std::array kRetryDelaysMs{250, 1000, 4000};

    [[noreturn]] void execGreeter(int socket, const char* executable, bool login) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      if (dup2(socket, STDIN_FILENO) < 0 || fcntl(STDIN_FILENO, F_SETFD, 0) < 0) {
        _exit(1);
      }
      if (socket != STDIN_FILENO) {
        close(socket);
      }
      if (!closeChildFileDescriptors() || setenv("WAYLAND_SOCKET", "0", 1) != 0) {
        _exit(1);
      }
      unsetenv("WAYLAND_DEBUG");
      unsetenv("DISPLAY");
      unsetenv("XAUTHORITY");
      unsetenv("LIBEI_SOCKET");
      unsetenv("XDG_ACTIVATION_TOKEN");
      unsetenv("DESKTOP_STARTUP_ID");
      unsetenv(kLaunchTokenEnvironment.data());
      unsetenv("NOTIFY_SOCKET");
      unsetenv("UMBRIEL_SOCKET");
      if (login) {
        unsetenv("WAYLAND_DISPLAY");
      } else {
        unsetenv(kLoginSocket);
      }
      execl(executable, executable, login ? "--login" : "--lock", nullptr);
      _exit(1);
    }
  } // namespace

  bool GreeterProcess::hasLoginSocket() {
    const char* path = std::getenv(kLoginSocket);
    return path != nullptr && path[0] == '/' && std::strlen(path) < sizeof(sockaddr_un::sun_path);
  }

  GreeterProcess::~GreeterProcess() { stop(); }

  bool GreeterProcess::start(wl_display* display, std::string executable, Mode mode, std::function<void()> ended) {
    struct stat info{};
    if (!executable.starts_with('/')
        || stat(executable.c_str(), &info) != 0
        || !S_ISREG(info.st_mode)
        || access(executable.c_str(), X_OK) != 0) {
      return false;
    }
    m_display = display;
    m_executable = std::move(executable);
    m_mode = mode;
    m_ended = std::move(ended);
    m_retries = 0;
    m_activated = false;
    m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), onTimer, this);
    if (m_timer == nullptr || !launch()) {
      stop();
      return false;
    }
    return true;
  }

  void GreeterProcess::stop() {
    detach();
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
      m_timer = nullptr;
    }
    m_ended = {};
    m_executable.clear();
  }

  bool GreeterProcess::launch() {
    int sockets[2];
    if (wl_event_source_timer_update(m_timer, kBindDeadlineMs) < 0
        || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0) {
      return false;
    }
    wl_client* client = wl_client_create(m_display, sockets[0]);
    if (client == nullptr) {
      close(sockets[0]);
      close(sockets[1]);
      return false;
    }
    const pid_t pid = fork();
    if (pid == 0) {
      close(sockets[0]);
      execGreeter(sockets[1], m_executable.c_str(), login());
    }
    close(sockets[1]);
    if (pid < 0) {
      wl_client_destroy(client);
      return false;
    }
    m_client = client;
    m_destroy.notify = onDestroy;
    wl_client_add_destroy_listener(m_client, &m_destroy);
    return true;
  }

  bool GreeterProcess::accept(wl_client* client) {
    if (!active()) {
      return true;
    }
    if (m_client != client) {
      return false;
    }
    m_bound = true;
    wl_event_source_timer_update(m_timer, 0);
    return true;
  }

  void GreeterProcess::activated() {
    if (!m_activated) {
      m_activated = true;
      m_retries = 0;
    }
  }

  void GreeterProcess::lockDestroyed() {
    if (m_client != nullptr) {
      // The lock object can be abandoned without closing the connection. Disconnect outside the request handler.
      m_bound = false;
      wl_event_source_timer_update(m_timer, 1);
    }
  }

  void GreeterProcess::detach() {
    if (m_client != nullptr) {
      wl_list_remove(&m_destroy.link);
      m_client = nullptr;
      m_bound = false;
    }
  }

  void GreeterProcess::onDestroy(wl_listener* listener, void* /*data*/) {
    GreeterProcess* self;
    self = wl_container_of(listener, self, m_destroy);
    self->detach();
    self->scheduleRecovery();
  }

  void GreeterProcess::scheduleRecovery() {
    // The client destroy signal precedes destruction of its lock resources. Never launch inline.
    int delay = 1;
    if (retryUntilUnlock()) {
      delay = kRetryDelaysMs[m_retries];
      m_retries = std::min(m_retries + 1, kRetryDelaysMs.size() - 1);
    }
    if (wl_event_source_timer_update(m_timer, delay) < 0) {
      kLog.error("could not schedule greeter recovery");
    }
  }

  int GreeterProcess::onTimer(void* data) {
    static_cast<GreeterProcess*>(data)->handleTimer();
    return 0;
  }

  void GreeterProcess::handleTimer() {
    if (m_client != nullptr) {
      if (!m_bound) {
        wl_client_destroy(m_client);
      }
      return;
    }
    // Login keeps its private host even before the first prompt locks (session/session_lock).
    if (retryUntilUnlock()) {
      if (!launch()) {
        scheduleRecovery();
      }
      return;
    }
    // A pending desktop lock gets one retry before reporting failure.
    if (m_retries == 0) {
      ++m_retries;
      if (launch()) {
        return;
      }
    }
    auto ended = std::move(m_ended);
    stop();
    ended();
  }

} // namespace umbriel
