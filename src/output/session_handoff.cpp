#include "output/session_handoff.h"

#include "output/handoff_image.h"
#include "scene/cairo_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace umbriel {
  namespace {
    constexpr auto kSocket = "UMBRIEL_HANDOFF_SOCKET";
    constexpr int kSeals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE;

    wlr_fbox crop(int w, int h, int width, int height) {
      const auto scale = std::min(static_cast<double>(w) / width, static_cast<double>(h) / height);
      return {(w - width * scale) / 2, (h - height * scale) / 2, width * scale, height * scale};
    }
  } // namespace

  SessionHandoff::~SessionHandoff() {
    reset();
    if (m_socket >= 0) {
      close(m_socket);
    }
  }

  void SessionHandoff::reset() {
    if (m_data) {
      munmap(std::exchange(m_data, nullptr), m_size);
      m_size = 0;
    }
  }

  void SessionHandoff::connectManager() {
    const char* path = std::getenv(kSocket);
    sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
    if (!path || *path != '/' || std::strlen(path) >= sizeof(address.sun_path)) {
      return;
    }
    std::memcpy(address.sun_path, path, std::strlen(path) + 1);
    unsetenv(kSocket);
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
      return;
    }
    ucred peer{};
    socklen_t len = sizeof(peer);
    if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0
        || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) != 0
        || len != sizeof(peer)
        || peer.uid != 0) {
      close(fd);
      return;
    }
    m_socket = fd;
    receiveFrame();
  }

  void SessionHandoff::receiveFrame() {
    // The F packet may contain one sealed, size-bounded memfd. An absent image keeps the opaque clear.
    pollfd peer{.fd = m_socket, .events = POLLIN, .revents = 0};
    // A client may exit while its replacement frame is being prepared.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (remaining.count() <= 0) {
        return;
      }
      const int ready = poll(&peer, 1, static_cast<int>(remaining.count()));
      if (ready > 0) {
        break;
      }
      if (ready == 0 || errno != EINTR) {
        return;
      }
    }
    char tag{};
    iovec part{&tag, 1};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    msghdr packet{};
    packet.msg_iov = &part;
    packet.msg_iovlen = 1;
    packet.msg_control = control;
    packet.msg_controllen = sizeof(control);
    const auto count = recvmsg(m_socket, &packet, MSG_CMSG_CLOEXEC);
    if (count < 0) {
      return;
    }
    const auto* header = CMSG_FIRSTHDR(&packet);
    if (!header || header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) {
      return;
    }
    const auto bytes = header->cmsg_len - CMSG_LEN(0);
    const auto* files = reinterpret_cast<const int*>(CMSG_DATA(header));
    if (count == 1 && tag == 'F' && bytes == sizeof(int) && !(packet.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
      struct stat st{};
      const int seals = fcntl(files[0], F_GET_SEALS);
      if (seals >= 0
          && (seals & kSeals) == kSeals
          && fstat(files[0], &st) == 0
          && S_ISREG(st.st_mode)
          && st.st_size > 0
          && st.st_size <= 128 * 1024 * 1024) {
        const auto size = static_cast<std::size_t>(st.st_size);
        void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, files[0], 0);
        if (data != MAP_FAILED) {
          m_data = data;
          m_size = size;
        }
      }
    }
    for (std::size_t i = 0; i < bytes / sizeof(int); ++i) {
      close(files[i]);
    }
  }

  StartupFrame SessionHandoff::startupFrame(wlr_scene_tree* tree, std::string_view connector) const {
    const auto frame = handoffImage({static_cast<const std::byte*>(m_data), m_size}, connector);
    if (!frame.pixels) {
      return {};
    }
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, frame.width, frame.height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(surface);
      return {};
    }
    const auto* src = static_cast<const uint32_t*>(frame.pixels);
    auto* dst = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(surface));
    std::transform(src, src + frame.width * frame.height, dst, [](uint32_t pixel) { return pixel | 0xff000000U; });
    cairo_surface_mark_dirty(surface);
    auto* buffer = createCairoBuffer(surface);
    auto* node = wlr_scene_buffer_create(tree, buffer);
    wlr_buffer_drop(buffer);
    return {node ? &node->node : nullptr, frame.width, frame.height};
  }

  void StartupFrame::place(const wlr_box& box) const {
    if (!node || box.width <= 0 || box.height <= 0) {
      return;
    }
    auto* buffer = wlr_scene_buffer_from_node(node);
    const auto source = crop(imageWidth, imageHeight, box.width, box.height);
    wlr_scene_node_set_position(node, box.x, box.y);
    wlr_scene_buffer_set_source_box(buffer, &source);
    wlr_scene_buffer_set_dest_size(buffer, box.width, box.height);
  }

  wlr_texture* SessionHandoff::exitFrame(wlr_renderer* renderer, std::string_view connector) const {
    const auto frame = handoffImage({static_cast<const std::byte*>(m_data), m_size}, connector);
    if (!frame.pixels) {
      return nullptr;
    }
    return wlr_texture_from_pixels(
        renderer, DRM_FORMAT_XRGB8888, frame.width * 4, frame.width, frame.height, frame.pixels
    );
  }

  void SessionHandoff::draw(wlr_render_pass* pass, wlr_texture* texture, wlr_output& output) {
    int width = 0, height = 0;
    wlr_output_transformed_resolution(&output, &width, &height);
    wlr_render_texture_options options{};
    options.texture = texture;
    options.src_box = crop(texture->width, texture->height, width, height);
    options.dst_box = {0, 0, output.width, output.height};
    // The wallpaper is upright, just like the startup scene buffer.
    options.transform = output.transform;
    options.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_texture(pass, &options);
  }

  void SessionHandoff::ready() {
    // Keep the sealed public image for outputs created after hotplug or VT resume.
    // prepareExit() releases it before requesting a fresh image.
    if (m_socket >= 0 && send(m_socket, "R", 1, MSG_NOSIGNAL) != 1) {
      reset();
      close(std::exchange(m_socket, -1));
    }
  }

  void SessionHandoff::prepareExit() {
    reset();
    if (m_socket >= 0 && send(m_socket, "P", 1, MSG_NOSIGNAL) == 1) {
      receiveFrame();
    }
  }

  void SessionHandoff::retire(wl_event_loop* loop) {
    reset();
    if (m_socket < 0 || send(m_socket, "E", 1, MSG_NOSIGNAL) != 1) {
      return;
    }
    // Keep serving device-pause events until the incoming backend owns the seat.
    // Allow the login manager to finish session preparation and wait for compositor
    // readiness. The peer normally releases us sooner or disconnects on failure.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    pollfd peer{.fd = m_socket, .events = POLLIN, .revents = 0};
    while (std::chrono::steady_clock::now() < deadline) {
      const auto result = poll(&peer, 1, 0);
      if (result > 0) {
        // A late frame reply must not be mistaken for permission to retire.
        char tag{};
        if (recv(m_socket, &tag, 1, MSG_DONTWAIT) != 1 || tag == 'D') {
          break;
        }
      } else if (result < 0 && errno != EINTR) {
        break;
      }
      if (wl_event_loop_dispatch(loop, 10) < 0) {
        break;
      }
    }
  }
} // namespace umbriel
