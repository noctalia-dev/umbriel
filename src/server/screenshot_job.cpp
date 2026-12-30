#include "server/screenshot_job.h"

#include <cstring>
#include <span>
#include <sys/socket.h>

namespace umbriel {
  namespace {
    constexpr size_t kMaxFds = 2 + (UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS + 1) * WLR_DMABUF_MAX_PLANES;

    bool transfer(int socket, ScreenshotJob& job, int& image, bool sending) {
      alignas(cmsghdr) std::array<char, CMSG_SPACE(kMaxFds * sizeof(int))> control{};
      iovec data{.iov_base = &job, .iov_len = sizeof(job)};
      msghdr message{};
      message.msg_iov = &data;
      message.msg_iovlen = 1;
      message.msg_control = control.data();
      message.msg_controllen = control.size();
      if (!sending
          && (recvmsg(socket, &message, MSG_CMSG_CLOEXEC) != sizeof(job)
              || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0)) {
        return false;
      }
      if (job.count == 0 || job.count > UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS || job.path[sizeof(job.path) - 1] != 0) {
        return false;
      }
      auto* header = CMSG_FIRSTHDR(&message);
      if (header == nullptr) {
        return false;
      }
      const bool cursorImage = job.pointer.fd >= 0;
      const auto frames = std::span(job.frames).first(job.count + (cursorImage ? 1 : 0));
      size_t count = cursorImage ? 2 : 1;
      for (const auto& frame : frames) {
        if (frame.dma.n_planes <= 0 || frame.dma.n_planes > WLR_DMABUF_MAX_PLANES) {
          return false;
        }
        count += frame.dma.n_planes;
      }
      const size_t bytes = count * sizeof(int);
      if (sending) {
        message.msg_controllen = CMSG_SPACE(bytes);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(bytes);
      } else if (
          header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS || header->cmsg_len != CMSG_LEN(bytes)
      ) {
        return false;
      }
      auto* cursor = CMSG_DATA(header);
      auto move = [&](int* fds, size_t size) {
        if (sending) {
          std::memcpy(cursor, fds, size);
        } else {
          std::memcpy(fds, cursor, size);
        }
        cursor += size;
      };
      move(&image, sizeof(image));
      if (cursorImage) {
        move(&job.pointer.fd, sizeof(job.pointer.fd));
      }
      for (auto& frame : frames) {
        move(frame.dma.fd, frame.dma.n_planes * sizeof(int));
      }
      return !sending || sendmsg(socket, &message, MSG_NOSIGNAL | MSG_DONTWAIT) == sizeof(job);
    }
  } // namespace

  bool sendScreenshotJob(int socket, ScreenshotJob& job, int image) { return transfer(socket, job, image, true); }

  bool receiveScreenshotJob(int socket, ScreenshotJob& job, int& image) { return transfer(socket, job, image, false); }
} // namespace umbriel
