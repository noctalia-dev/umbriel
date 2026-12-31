#include "server/clipboard_image.h"

#include "core/file_transfer.h"
#include "core/process.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <unistd.h>

namespace umbriel {
  namespace {
    struct ClipboardImage : wlr_data_source {
      int png;
      // A receiver can leave its pipe unread. Limit simultaneous transfers
      // and let the normal child reaper collect completed ones.
      std::array<pid_t, 8> senders{};

      static void send(wlr_data_source* source, const char* /*mime*/, int fd) {
        auto* image = static_cast<ClipboardImage*>(source);
        auto* slot = std::ranges::find_if(image->senders, [](pid_t pid) {
          return pid <= 0 || (kill(pid, 0) < 0 && errno == ESRCH);
        });
        if (slot == image->senders.end()) {
          close(fd);
          return;
        }
        *slot = fork();
        if (*slot == 0) {
          resetChildSignalState();
          alarm(30);
          if (dup2(image->png, STDIN_FILENO) < 0 || dup2(fd, STDOUT_FILENO) < 0 || !closeChildFileDescriptors()) {
            _exit(1);
          }
          _exit(sendFile(STDIN_FILENO, STDOUT_FILENO) ? 0 : 1);
        }
        close(fd);
      }

      static void destroy(wlr_data_source* source) {
        auto* image = static_cast<ClipboardImage*>(source);
        close(image->png);
        delete image;
      }
    };
  } // namespace

  void setClipboardImage(wlr_seat* seat, wl_display* display, int png) {
    static constexpr wlr_data_source_impl impl{
        .send = ClipboardImage::send,
        .accept = nullptr,
        .destroy = ClipboardImage::destroy,
        .dnd_drop = nullptr,
        .dnd_finish = nullptr,
        .dnd_action = nullptr,
    };
    auto* image = new ClipboardImage{};
    image->png = png;
    wlr_data_source_init(image, &impl);
    auto** mime = static_cast<char**>(wl_array_add(&image->mime_types, sizeof(char*)));
    if (mime == nullptr || (*mime = strdup("image/png")) == nullptr) {
      wlr_data_source_destroy(image);
      return;
    }
    wlr_seat_set_selection(seat, image, wl_display_next_serial(display));
  }
} // namespace umbriel
