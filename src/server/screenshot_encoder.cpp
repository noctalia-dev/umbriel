#include "server/screenshot_encoder.h"

#include "core/log.h"
#include "core/process.h"

#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("screenshot");
    constexpr int kIdleMs = 30000;
  } // namespace

  EncodedScreenshot::~EncodedScreenshot() {
    if (m_pointer.fd >= 0) {
      close(m_pointer.fd);
    }
    if (m_image >= 0) {
      close(m_image);
    }
  }

  ScreenshotEncoder::ScreenshotEncoder(wl_event_loop* loop, Hooks hooks) : m_loop(loop), m_hooks(std::move(hooks)) {}

  ScreenshotEncoder::~ScreenshotEncoder() { stop(); }

  bool ScreenshotEncoder::start(int drm) {
    int channel[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel) != 0) {
      return false;
    }
    const pid_t pid = fork();
    if (pid == 0) {
      resetChildSignalState();
      if (dup2(channel[1], STDIN_FILENO) < 0
          || (drm >= 0 && dup2(drm, STDOUT_FILENO) < 0)
          || !closeChildFileDescriptors()) {
        _exit(1);
      }
      execl("/proc/self/exe", "umbriel", "--screenshot-worker", nullptr);
      _exit(1);
    }
    close(channel[1]);
    m_socket = channel[0];
    m_ready = wl_event_loop_add_fd(
        m_loop, m_socket, WL_EVENT_READABLE,
        [](int, uint32_t, void* data) {
          static_cast<ScreenshotEncoder*>(data)->finish();
          return 0;
        },
        this
    );
    m_idle = wl_event_loop_add_timer(
        m_loop,
        [](void* data) {
          static_cast<ScreenshotEncoder*>(data)->stop();
          return 0;
        },
        this
    );
    return pid >= 0 && m_ready != nullptr && m_idle != nullptr;
  }

  bool ScreenshotEncoder::submit(ScreenshotJob& job, int drm) {
    if (job.pointer.width > 0) {
      job.pointer.fd = memfd_create("umbriel-pointer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
      if (job.pointer.fd < 0) {
        return false;
      }
    }
    job.software = drm < 0;
    m_current.emplace(memfd_create("umbriel-screenshot", MFD_CLOEXEC | MFD_ALLOW_SEALING), job.pointer);
    if (m_current->image() < 0
        || (m_socket < 0 && !start(drm))
        || !sendScreenshotJob(m_socket, job, m_current->image())) {
      stop();
      return false;
    }
    updateIdleTimer();
    return true;
  }

  void ScreenshotEncoder::finish() {
    if (!m_current) {
      m_hooks.failed();
      return;
    }
    ScreenshotJobResult result{};
    if (recv(m_socket, &result, sizeof(result), MSG_DONTWAIT) != sizeof(result)
        || lseek(m_current->image(), 0, SEEK_SET) < 0) {
      kLog.error("screenshot encoding failed");
      m_hooks.failed();
      return;
    }
    if (result == ScreenshotJobResult::SaveFailed) {
      kLog.error("could not save screenshot");
    }
    EncodedScreenshot finished = std::move(*m_current);
    m_current.reset();
    m_hooks.finished(finished);
    updateIdleTimer();
  }

  void ScreenshotEncoder::expectJob(bool expected) {
    m_jobExpected = expected;
    updateIdleTimer();
  }

  void ScreenshotEncoder::updateIdleTimer() {
    if (m_idle != nullptr) {
      wl_event_source_timer_update(m_idle, m_jobExpected || busy() ? 0 : kIdleMs);
    }
  }

  void ScreenshotEncoder::stop() {
    if (m_ready != nullptr) {
      wl_event_source_remove(std::exchange(m_ready, nullptr));
    }
    if (m_idle != nullptr) {
      wl_event_source_remove(std::exchange(m_idle, nullptr));
    }
    if (m_socket >= 0) {
      close(std::exchange(m_socket, -1));
    }
    m_current.reset();
  }
} // namespace umbriel
