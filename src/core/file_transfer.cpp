#include "core/file_transfer.h"

#include <cerrno>
#include <poll.h>
#include <sys/sendfile.h>

namespace umbriel {
  bool sendFile(int source, int destination) {
    off_t offset = 0;
    for (;;) {
      const auto count = sendfile(destination, source, &offset, 1U << 20);
      if (count == 0) {
        return true;
      }
      if (count < 0 && errno != EINTR) {
        pollfd output{.fd = destination, .events = POLLOUT, .revents = 0};
        if (errno != EAGAIN || poll(&output, 1, 5000) <= 0) {
          return false;
        }
      }
    }
  }
} // namespace umbriel
