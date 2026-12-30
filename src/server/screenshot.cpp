#include "server/screenshot.h"

#include "config/config.h"
#include "config/keybind_parse.h"
#include "core/log.h"
#include "core/process.h"
#include "input/cursor.h"
#include "input/keyboard.h"
#include "input/seat.h"
#include "input/text_input.h"
#include "lock/session_lock.h"
#include "output/frame_schedule.h"
#include "output/output.h"
#include "scene/capture_overlay.h"
#include "scene/color_picker_overlay.h"
#include "scene/region_overlay.h"
#include "scene/scene_roots.h"
#include "server/keyboards.h"
#include "server/region_selection.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <png.h>
#include <poll.h>
#include <span>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

extern "C" {
#include <wlr/render/dmabuf.h>
}

namespace umbriel {
  namespace {
    using Mode = ScreenshotProtocol::Mode;
    using Action = ScreenshotProtocol::Action;
    constexpr Logger kLog("screenshot");
    constexpr int64_t kMaxPixels = 64 * 1024 * 1024;

    using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;

    bool captureAvailable(const Server& server) {
      if (!outputFrameAllowed(server.sessionState().stopping(), server.session())) {
        return false;
      }
      // A pending lock may still show the desktop. Wait for secure frames on every output
      // (protocol/session_lock_handoff).
      const auto* lock = server.lock().session();
      return server.sessionState().hidden() ? lock != nullptr && lock->locked() : lock == nullptr;
    }

    struct Frame {
      wlr_dmabuf_attributes dma;
      wlr_box box;
      double scale;
    };

    // A single sequenced packet owns the whole capture, including a descriptor
    // for the result and one for each image plane. Only our worker receives it.
    struct Job {
      // A cursor, if present, follows the desktop frames and is never part of their composition.
      std::array<Frame, UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS + 1> frames;
      ScreenshotProtocol::Pointer pointer;
      size_t count;
      int width, height;
      time_t when;
      bool software;
      bool raw;
      bool separate;
      char path[4096];
    };

    constexpr size_t kMaxFds = 2 + (UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS + 1) * WLR_DMABUF_MAX_PLANES;

    bool transfer(int socket, Job& job, int& png, bool sending) {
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
      move(&png, sizeof(png));
      if (cursorImage) {
        move(&job.pointer.fd, sizeof(job.pointer.fd));
      }
      for (auto& frame : frames) {
        move(frame.dma.fd, frame.dma.n_planes * sizeof(int));
      }
      return !sending || sendmsg(socket, &message, MSG_NOSIGNAL | MSG_DONTWAIT) == sizeof(job);
    }

    Surface readFrame(wlr_renderer* renderer, wlr_dmabuf_attributes& dma, const wlr_box& source, bool alpha = false) {
      Surface surface(nullptr, cairo_surface_destroy);
      std::unique_ptr<wlr_texture, decltype(&wlr_texture_destroy)> texture(
          wlr_texture_from_dmabuf(renderer, &dma), wlr_texture_destroy
      );
      if (!texture) {
        return surface;
      }
      surface.reset(
          cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, source.width, source.height)
      );
      // Read RGBA, available on every GLES renderer. Scaling treats all three color
      // channels identically and the encoder drops the unused fourth byte.
      const wlr_texture_read_pixels_options options{
          .data = cairo_image_surface_get_data(surface.get()),
          .format = DRM_FORMAT_ABGR8888,
          .stride = static_cast<uint32_t>(cairo_image_surface_get_stride(surface.get())),
          .dst_x = 0,
          .dst_y = 0,
          .src_box = source,
      };
      if (options.data == nullptr || !wlr_texture_read_pixels(texture.get(), &options)) {
        surface.reset();
      } else {
        cairo_surface_mark_dirty(surface.get());
      }
      return surface;
    }

    Surface compose(wlr_renderer* renderer, std::span<Frame> frames, int width, int height) {
      // For a native-scale crop inside one output, transfer only the selected pixels from the GPU.
      const auto& first = frames.front();
      const auto& placement = first.box;
      if (frames.size() == 1
          && placement.width == first.dma.width
          && placement.height == first.dma.height
          && placement.x <= 0
          && placement.y <= 0
          && placement.x + placement.width >= width
          && placement.y + placement.height >= height) {
        return readFrame(renderer, frames.front().dma, {-placement.x, -placement.y, width, height});
      }
      Surface surface(cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height), cairo_surface_destroy);
      std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(cairo_create(surface.get()), cairo_destroy);
      for (auto& frame : frames) {
        const auto& box = frame.box;
        auto image = readFrame(renderer, frame.dma, {0, 0, frame.dma.width, frame.dma.height});
        if (!image) {
          surface.reset();
          return surface;
        }
        auto* source = image.get();
        cairo_save(context.get());
        cairo_translate(context.get(), box.x, box.y);
        cairo_scale(
            context.get(), static_cast<double>(box.width) / cairo_image_surface_get_width(source),
            static_cast<double>(box.height) / cairo_image_surface_get_height(source)
        );
        cairo_set_source_surface(context.get(), source, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(context.get()), CAIRO_EXTEND_PAD);
        cairo_rectangle(
            context.get(), 0, 0, cairo_image_surface_get_width(source), cairo_image_surface_get_height(source)
        );
        cairo_fill(context.get());
        cairo_restore(context.get());
      }
      if (cairo_status(context.get()) != CAIRO_STATUS_SUCCESS) {
        surface.reset();
      }
      return surface;
    }

    bool encode(FILE* file, cairo_surface_t* surface) {
      auto* png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
      if (png == nullptr) {
        return false;
      }
      auto* info = png_create_info_struct(png);
      if (info == nullptr || setjmp(png_jmpbuf(png)) != 0) {
        png_destroy_write_struct(&png, &info);
        return false;
      }
      png_init_io(png, file);
      png_set_compression_level(png, 1);
      png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_NONE);
      const int height = cairo_image_surface_get_height(surface);
      png_set_IHDR(
          png, info, cairo_image_surface_get_width(surface), height, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
          PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE
      );
      png_write_info(png, info);
      png_set_filler(png, 0, PNG_FILLER_AFTER);
      cairo_surface_flush(surface);
      auto* row = cairo_image_surface_get_data(surface);
      for (int y = 0; y < height; ++y) {
        png_write_row(png, row);
        row += cairo_image_surface_get_stride(surface);
      }
      png_write_end(png, info);
      png_destroy_write_struct(&png, &info);
      return true;
    }

    // Each paste starts at offset zero, even when several receivers read concurrently.
    bool sendPng(int source, int destination) {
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

    bool savePng(int png, const std::string& pattern, time_t when) {
      std::tm local{};
      std::array<char, 4096> name{};
      if (localtime_r(&when, &local) == nullptr
          || std::strftime(name.data(), name.size(), pattern.c_str(), &local) == 0) {
        return false;
      }
      std::filesystem::path path(name.data());
      if (path.filename().empty()) {
        return false;
      }
      if (pattern.starts_with("~/")) {
        const char* home = std::getenv("HOME");
        if (home == nullptr) {
          return false;
        }
        // Joining an absolute path would discard home, and `~//name` leaves one after the first slash.
        path = home / std::filesystem::path(name.data() + 1).relative_path();
      }
      std::error_code ec;
      if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
          return false;
        }
      }
      for (int i = 0; i < 1000; ++i) {
        auto candidate = path;
        if (i != 0) {
          candidate.replace_filename(path.stem().string() + "-" + std::to_string(i) + path.extension().string());
        }
        const int file = open(candidate.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
        if (file < 0) {
          if (errno == EEXIST) {
            continue;
          }
          return false;
        }
        const bool sent = sendPng(png, file);
        if (close(file) != 0 || !sent) {
          unlink(candidate.c_str());
          return false;
        }
        return true;
      }
      return false;
    }

    enum class Result : uint8_t { Ready, SaveFailed };

    bool writeRgba(int fd, cairo_surface_t* surface, bool alpha, bool last = true) {
      cairo_surface_flush(surface);
      auto* bytes = cairo_image_surface_get_data(surface);
      const auto size =
          static_cast<size_t>(cairo_image_surface_get_width(surface)) * cairo_image_surface_get_height(surface) * 4;
      for (size_t i = 3; i < size; i += 4) {
        if (!alpha) {
          // Cairo leaves the fourth byte undefined on RGB24 surfaces.
          bytes[i] = 255;
        } else if (bytes[i] != 255) {
          // Wayland sprites are premultiplied. The shell composites straight RGBA.
          const unsigned a = bytes[i];
          for (size_t channel = i - 3; channel < i; ++channel) {
            bytes[channel] = a == 0 ? 0 : static_cast<uint8_t>(std::min(255U, (bytes[channel] * 255U + a / 2) / a));
          }
        }
      }
      size_t offset = 0;
      while (offset < size) {
        const auto count = write(fd, bytes + offset, size - offset);
        if (count < 0 && errno == EINTR) {
          continue;
        }
        if (count <= 0) {
          return false;
        }
        offset += static_cast<size_t>(count);
      }
      return !last
          || (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) == 0 && close(fd) == 0);
    }

    bool writePointer(wlr_renderer* renderer, wlr_dmabuf_attributes& dma, const ScreenshotProtocol::Pointer& pointer) {
      auto image = readFrame(renderer, dma, {0, 0, dma.width, dma.height}, true);
      wlr_dmabuf_attributes_finish(&dma);
      if (!image) {
        return false;
      }
      if (pointer.width != cairo_image_surface_get_width(image.get())
          || pointer.height != cairo_image_surface_get_height(image.get())) {
        Surface scaled(
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pointer.width, pointer.height), cairo_surface_destroy
        );
        std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(cairo_create(scaled.get()), cairo_destroy);
        cairo_scale(
            context.get(), static_cast<double>(pointer.width) / cairo_image_surface_get_width(image.get()),
            static_cast<double>(pointer.height) / cairo_image_surface_get_height(image.get())
        );
        cairo_set_source_surface(context.get(), image.get(), 0, 0);
        cairo_paint(context.get());
        if (cairo_status(context.get()) != CAIRO_STATUS_SUCCESS) {
          return false;
        }
        image = std::move(scaled);
      }
      return writeRgba(pointer.fd, image.get(), true);
    }

    bool deliver(wlr_renderer* renderer, Job& job, int png) {
      auto frames = std::span(job.frames).first(job.count);
      if (job.separate) {
        // Keep native pixels and frame order, without scaling or allocating a desktop-sized canvas.
        for (auto& frame : frames) {
          auto& dma = frame.dma;
          auto image = readFrame(renderer, dma, {0, 0, dma.width, dma.height});
          wlr_dmabuf_attributes_finish(&dma);
          if (!image || !writeRgba(png, image.get(), false, &frame == &frames.back())) {
            return false;
          }
        }
        const Result result = Result::Ready;
        return (job.pointer.fd < 0 || writePointer(renderer, job.frames[job.count].dma, job.pointer))
            && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
      }
      Surface surface = compose(renderer, frames, job.width, job.height);
      for (auto& frame : frames) {
        wlr_dmabuf_attributes_finish(&frame.dma);
      }
      if (!surface) {
        return false;
      }
      if (job.raw) {
        const Result result = Result::Ready;
        return (job.pointer.fd < 0 || writePointer(renderer, job.frames[job.count].dma, job.pointer))
            && writeRgba(png, surface.get(), false)
            && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
      }
      FILE* file = fdopen(png, "wb");
      if (file == nullptr || !encode(file, surface.get()) || fflush(file) != 0) {
        return false;
      }
      const Result result = job.path[0] == 0 || savePng(png, job.path, job.when) ? Result::Ready : Result::SaveFailed;
      return fclose(file) == 0 && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
    }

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
          _exit(sendPng(STDIN_FILENO, STDOUT_FILENO) ? 0 : 1);
        }
        close(fd);
      }

      static void destroy(wlr_data_source* source) {
        auto* image = static_cast<ClipboardImage*>(source);
        close(image->png);
        delete image;
      }
    };

    void setClipboard(Server& server, int fd) {
      static constexpr wlr_data_source_impl impl{
          .send = ClipboardImage::send,
          .accept = nullptr,
          .destroy = ClipboardImage::destroy,
          .dnd_drop = nullptr,
          .dnd_finish = nullptr,
          .dnd_action = nullptr,
      };
      auto* image = new ClipboardImage{};
      image->png = fd;
      wlr_data_source_init(image, &impl);
      auto** mime = static_cast<char**>(wl_array_add(&image->mime_types, sizeof(char*)));
      if (mime == nullptr || (*mime = strdup("image/png")) == nullptr) {
        wlr_data_source_destroy(image);
        return;
      }
      wlr_seat_set_selection(server.seat()->wlr(), image, wl_display_next_serial(server.display()));
    }
  } // namespace

  // The socket is private to the compositor and its child. A fresh process
  // gives the worker its own GL context, with no inherited driver state.
  int runScreenshotWorker() {
    std::unique_ptr<wlr_renderer, decltype(&wlr_renderer_destroy)> renderer(nullptr, wlr_renderer_destroy);
    Job job{};
    int png = -1;
    while (transfer(STDIN_FILENO, job, png, false)) {
      alarm(30);
      if (!renderer) {
        if (job.software) {
          setenv("WLR_RENDERER_FORCE_SOFTWARE", "1", 1);
          renderer.reset(fx_renderer_create(nullptr));
        } else {
          renderer.reset(fx_renderer_create_with_drm_fd_gbm(STDOUT_FILENO));
        }
        if (!renderer) {
          return 1;
        }
      }
      if (!deliver(renderer.get(), job, png)) {
        return 1;
      }
      alarm(0);
    }
    return 0;
  }

  struct Screenshots::Pending {
    Job job{};
    std::vector<std::unique_ptr<wlr_buffer, decltype(&wlr_buffer_drop)>> buffers;
    wlr_fbox pointerBox{};
    wlr_dmabuf_attributes pointerDma{};
    RegionSelection selection;
    RegionModifier modifier = RegionModifier::None;
    CaptureOverlay overlay;
    std::variant<RegionOverlay, ColorPickerOverlay> controls;
    Mode mode = Mode::Image;
    Action action = Action::Default;
    std::vector<ScreenshotProtocol::Frame> outputs;
    size_t selected = 0;
    int sampleX = 0, sampleY = 0;
    int pointerX = -1, pointerY = -1;
    Surface tile{nullptr, cairo_surface_destroy};
    wlr_box tileBox{};
    std::optional<uint32_t> color;
    int zoom = 12;
    double scroll = 0;
    std::string command;
    bool copy = false;
    bool lockScreen = false;
    bool requireConfirmation = true;
    bool live = false;
    int64_t pixels = 0;

    RegionSelection::Modifier modifierState(Server& server) const {
      using State = RegionSelection::Modifier;
      bool held = false;
      switch (modifier) {
      case RegionModifier::None:
        return State::None;
      case RegionModifier::Super:
        held = (server.bindings().modifiers() & WLR_MODIFIER_LOGO) != 0;
        break;
      case RegionModifier::Ctrl:
        held = (server.bindings().modifiers() & WLR_MODIFIER_CTRL) != 0;
        break;
      case RegionModifier::Alt:
        held = (server.bindings().modifiers() & WLR_MODIFIER_ALT) != 0;
        break;
      case RegionModifier::Shift:
        held = (server.bindings().modifiers() & WLR_MODIFIER_SHIFT) != 0;
        break;
      case RegionModifier::Space:
        held = std::ranges::any_of(server.keyboards().all(), [&](const auto& keyboard) {
          return keyboard
              && keyboard->wlr()
              && (!server.inputMethodRelay() || !server.inputMethodRelay()->ownsKeyboard(keyboard->wlr()))
              && keyboard->holdsKeysym(XKB_KEY_space);
        });
        break;
      }
      return held ? State::Held : State::Released;
    }

    RegionOverlay::Shortcuts shortcuts() const {
      if (mode != Mode::Image) {
        return {};
      }
      return {.copy = command.empty(), .save = job.raw};
    }

    // Frozen pixels never change. Read one small tile as the pointer crosses its
    // boundary, then use the same sample for the preview and the final reply.
    std::optional<uint32_t> sample(wlr_renderer* renderer) {
      auto& dma = job.frames[selected].dma;
      if (!tile || !wlr_box_contains_point(&tileBox, sampleX, sampleY)) {
        const int w = std::min(dma.width, 64);
        const int h = std::min(dma.height, 64);
        tileBox = {std::clamp(sampleX - w / 2, 0, dma.width - w), std::clamp(sampleY - h / 2, 0, dma.height - h), w, h};
        tile = readFrame(renderer, dma, tileBox);
        if (!tile) {
          return std::nullopt;
        }
      }
      const auto* pixel = cairo_image_surface_get_data(tile.get())
          + (sampleY - tileBox.y) * cairo_image_surface_get_stride(tile.get())
          + (sampleX - tileBox.x) * 4;
      return (pixel[0] << 16) | (pixel[1] << 8) | pixel[2];
    }

    static wlr_box outputBox(DesktopOutput& output) {
      auto* scene = output.sceneOutput();
      wlr_box box{scene->x, scene->y, 0, 0};
      wlr_output_effective_resolution(output.wlr(), &box.width, &box.height);
      return box;
    }

    bool snapshot(DesktopOutput& output, wlr_scene_node* root, Frame& frame) {
      wlr_scene_output_state_options options{};
      if (root == nullptr) {
        Output::from(&output)->applyWorkspaceReveal(options);
      }
      auto& buffer = buffers.emplace_back(
          umbrielfx_scene_snapshot(output.sceneOutput(), root, &options, &frame.box), wlr_buffer_drop
      );
      if (!buffer || !wlr_buffer_get_dmabuf(buffer.get(), &frame.dma)) {
        return false;
      }
      pixels += static_cast<int64_t>(frame.dma.width) * frame.dma.height;
      return pixels <= kMaxPixels;
    }

    // Only the layout is needed to draw a live selector. Resolve outputs again
    // at confirmation so the interaction never retains an output pointer.
    bool captureLive(Server& server) {
      job.count = 0;
      job.when = std::time(nullptr);
      for (const auto& output : server.desktopOutputs().all()) {
        if (!output->wlr()->enabled || !output->sceneOutput()) {
          continue;
        }
        const auto box = outputBox(*output);
        wlr_box hit{};
        if (!wlr_box_intersection(&hit, &box, &selection.box)) {
          continue;
        }
        if (job.count >= UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS) {
          return false;
        }
        auto& frame = job.frames[job.count++];
        frame.scale = output->wlr()->scale;
        if (!snapshot(*output, nullptr, frame)) {
          return false;
        }
      }
      return job.count > 0;
    }

    void freezePointer(Server& server) {
      auto* cursor = server.cursor();
      if (!cursor->visible()) {
        return;
      }
      const auto* seatCursor = cursor->wlr();
      auto* output = wlr_output_layout_output_at(server.desktopOutputs().layout(), seatCursor->x, seatCursor->y);
      if (!output) {
        return;
      }
      wlr_output_cursor* sprite = nullptr;
      wl_list_for_each(sprite, &output->cursors, link) {
        if (!sprite->visible || !sprite->enabled || sprite->texture == nullptr) {
          continue;
        }
        // Keep the cursor image and hotspot from the same instant as the captured scene.
        auto& snapshot = buffers.emplace_back(umbrielfx_cursor_snapshot(sprite), wlr_buffer_drop);
        if (snapshot && wlr_buffer_get_dmabuf(snapshot.get(), &pointerDma)) {
          const double scale = output->scale;
          pointerBox = {
              seatCursor->x - sprite->hotspot_x / scale, seatCursor->y - sprite->hotspot_y / scale,
              sprite->width / scale, sprite->height / scale
          };
        }
        return;
      }
    }

    void placePointer(double x, double y, double scale) {
      if (pointerBox.width == 0) {
        return;
      }
      const double left = std::round((pointerBox.x - x) * scale);
      const double top = std::round((pointerBox.y - y) * scale);
      const double width = std::round(pointerBox.width * scale);
      const double height = std::round(pointerBox.height * scale);
      if (width < 1
          || height < 1
          || width > 1024
          || height > 1024
          || left >= job.width
          || top >= job.height
          || left + width <= 0
          || top + height <= 0) {
        return;
      }
      job.pointer.x = static_cast<int>(left);
      job.pointer.y = static_cast<int>(top);
      job.pointer.width = static_cast<int>(width);
      job.pointer.height = static_cast<int>(height);
      job.frames[job.count].dma = pointerDma;
    }

    // A region uses the highest scale among intersecting outputs, including
    // when it spans outputs with different scales or negative origins.
    double scaleFor(const wlr_box& area) const {
      double scale = 0;
      for (const auto& frame : std::span(job.frames).first(job.count)) {
        wlr_box hit{};
        if (wlr_box_intersection(&hit, &area, &frame.box)) {
          scale = std::max(scale, frame.scale);
        }
      }
      return scale;
    }

    void configureRegion(const Config::Screenshot& settings, const ScreenshotProtocol::Request* request) {
      auto& style = std::get<RegionOverlay>(controls);
      if (request) {
        restoreRegion(*request);
      }
      if (request && request->region) {
        const auto& options = *request->region;
        modifier = options.modifier;
        style.borderWidth = options.borderWidth;
        style.dimOpacity = options.dimOpacity;
        style.showHint = options.showHint;
        style.showDimensions = options.showDimensions;
      } else {
        // Version 1 used the compositor's hints and direct dragging.
        if (!request) {
          modifier = settings.regionModifier;
          style.borderWidth = settings.regionBorderWidth;
          style.dimOpacity = settings.regionDimOpacity;
        }
        style.showHint = settings.showRegionHint;
        style.showDimensions = settings.showRegionDimensions;
      }
      selection.outerMargin =
          std::max(modifier == RegionModifier::None ? RegionSelection::kEdgeMargin : 15, style.handleReach());
    }

    void restoreRegion(const ScreenshotProtocol::Request& request) {
      // Clip in wide arithmetic before passing client coordinates to wlroots.
      const auto& bounds = selection.bounds;
      const int x = std::max(bounds.x, request.x);
      const int y = std::max(bounds.y, request.y);
      const auto right = std::min<int64_t>(bounds.x + bounds.width, int64_t{request.x} + request.width);
      const auto bottom = std::min<int64_t>(bounds.y + bounds.height, int64_t{request.y} + request.height);
      if (right <= x || bottom <= y) {
        return;
      }
      const wlr_box clipped{x, y, static_cast<int>(right - x), static_cast<int>(bottom - y)};
      if (scaleFor(clipped) > 0) {
        selection.box = clipped;
      }
    }

    bool crop(const wlr_box& area) {
      const auto scale = scaleFor(area);
      const double width = std::round(area.width * scale);
      const double height = std::round(area.height * scale);
      if (width < 1 || height < 1 || width * height > kMaxPixels) {
        return false;
      }
      job.width = static_cast<int>(width);
      job.height = static_cast<int>(height);
      size_t count = 0;
      for (auto frame : std::span(job.frames).first(job.count)) {
        auto& box = frame.box;
        wlr_box hit{};
        if (!wlr_box_intersection(&hit, &box, &area)) {
          continue;
        }
        // Round shared edges once in desktop coordinates so fractional scales leave no seams.
        double left = (static_cast<double>(box.x) - area.x) * scale;
        double top = (static_cast<double>(box.y) - area.y) * scale;
        double right = left + box.width * scale;
        double bottom = top + box.height * scale;
        if (std::max({std::abs(left), std::abs(top), right, bottom}) > kMaxPixels) {
          return false;
        }
        box.x = static_cast<int>(std::round(left));
        box.y = static_cast<int>(std::round(top));
        box.width = static_cast<int>(std::round(right)) - box.x;
        box.height = static_cast<int>(std::round(bottom)) - box.y;
        job.frames[count++] = frame;
      }
      job.count = count;
      placePointer(area.x, area.y, scale);
      return count > 0;
    }
  };

  Screenshots::Screenshots() = default;
  Screenshots::~Screenshots() = default;
  void Screenshots::initialize(Server& server) {
    m_server = &server;
    m_protocol.initialize(server, *this);
  }

  bool Screenshots::take(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<ScreenshotArg>(bind);
    if (arg == nullptr) {
      return capture(server, bind, error);
    }
    if (arg->pick
        && std::ranges::count_if(
               server.desktopOutputs().all(), [](const auto& output) { return output->wlr()->enabled; }
           ) == 1) {
      // Nothing to choose from.
      Keybind direct = bind;
      std::get<ScreenshotArg>(direct.payload).pick = false;
      return take(server, direct, error);
    }
    if (const auto* directory = arg->value(ScreenshotOption::Directory);
        directory != nullptr && !directory->starts_with('/') && !directory->starts_with("~/")) {
      return ScreenshotProtocol::reject(error, "the screenshot directory must be absolute or start with ~/");
    }
    if (arg->pipe.empty() && m_protocol.handlesActions()) {
      return m_protocol.captureForHandler(bind, error);
    }
    for (const auto& given : arg->options) {
      const auto& spec = screenshotOptionSpecs()[static_cast<size_t>(given.option)];
      if (spec.scope == ScreenshotOptionSpec::Scope::Shell) {
        return ScreenshotProtocol::reject(
            error, std::format("--{} needs a running shell that handles screenshots", spec.name)
        );
      }
    }
    return capture(server, bind, error);
  }

  bool Screenshots::start(Server& server) {
    const int drm = wlr_renderer_get_drm_fd(server.renderer());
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
    auto* loop = wl_display_get_event_loop(server.display());
    m_ready = wl_event_loop_add_fd(
        loop, m_socket, WL_EVENT_READABLE,
        [](int, uint32_t, void* data) {
          static_cast<Screenshots*>(data)->finish();
          return 0;
        },
        this
    );
    m_idle = wl_event_loop_add_timer(
        loop,
        [](void* data) {
          static_cast<Screenshots*>(data)->cancel();
          return 0;
        },
        this
    );
    return pid >= 0 && m_ready != nullptr && m_idle != nullptr;
  }

  bool Screenshots::capture(
      Server& server, const Keybind& bind, std::string* error, const ScreenshotProtocol::Request* request
  ) {
    const auto reject = [error](const char* reason) { return ScreenshotProtocol::reject(error, reason); };
    if (!captureAvailable(server)) {
      return reject("cannot capture during a lock transition or inactive session");
    }
    if (m_selection || m_queued) {
      return reject("a screenshot is already in progress");
    }
    const auto* arg = payloadIf<ScreenshotArg>(bind);
    if (arg == nullptr) {
      return reject("missing screenshot arguments");
    }
    auto settings = config().screenshot;
    settings.freezeScreen = arg->enabled(ScreenshotOption::FreezeScreen, settings.freezeScreen);
    settings.confirmRegion = arg->enabled(ScreenshotOption::ConfirmRegion, settings.confirmRegion);
    settings.saveToFile = arg->enabled(ScreenshotOption::SaveToFile, settings.saveToFile);
    settings.copyToClipboard = arg->enabled(ScreenshotOption::CopyToClipboard, settings.copyToClipboard);
    if (const auto* directory = arg->value(ScreenshotOption::Directory)) {
      // Only the configured file name is a strftime pattern.
      std::string path;
      for (const char character : *directory) {
        path.append(character == '%' ? 2 : 1, character);
      }
      settings.path = path + "/" + settings.path.substr(settings.path.rfind('/') + 1);
    }
    const Mode mode = request ? request->mode : arg->pick ? Mode::PickOutput : Mode::Image;
    const bool region = bind.action == KeybindAction::ScreenshotRegion;
    const bool interactive = region || mode == Mode::PickOutput || mode == Mode::PickColor;
    const bool locked = server.sessionState().hidden();
    if (locked
        && (interactive
            || (bind.action != KeybindAction::ScreenshotOutput && bind.action != KeybindAction::ScreenshotAll))) {
      return reject("only output and desktop screenshots are available while locked");
    }
    const auto input = interactive ? server.cursor()->selectionInput() : Cursor::SelectionInput::Ready;
    if (input == Cursor::SelectionInput::Blocked) {
      return reject("cannot select during another grab");
    }
    const bool standalone = arg->pipe.empty() && !request;
    const bool copy = standalone && settings.copyToClipboard;
    const std::string path = standalone && settings.saveToFile ? settings.path : "";
    if (standalone && settings.saveToFile && (path.empty() || path.contains('\0'))) {
      return reject("invalid screenshot file path");
    }
    if (standalone && !copy && path.empty()) {
      return reject("no screenshot destination enabled");
    }

    const time_t when = std::time(nullptr);
    std::vector<DesktopOutput*> targets;
    // Never traverse the desktop underneath the lock, even when the locker leaves a transparent area.
    wlr_scene_node* root = locked ? &server.sceneRoots().tree(SceneRoot::Lock)->node : nullptr;
    wlr_fbox windowPosition{};
    if (bind.action == KeybindAction::ScreenshotWindow) {
      View* view = request && request->window ? request->window : focusedWindow(server);
      if (view == nullptr || !view->mapped() || view->captureBlocked() || view->captureTree() == nullptr) {
        return reject("no capturable window");
      }
      root = &view->captureTree()->node;
      windowPosition = view->fractionalPresentedBox();
      targets.push_back(view->currentOutput());
    } else if (bind.action == KeybindAction::ScreenshotOutput && mode != Mode::PickOutput) {
      targets.push_back(
          arg->output.empty() ? server.desktopOutputs().preferred() : server.desktopOutputs().named(arg->output)
      );
    } else {
      for (const auto& output : server.desktopOutputs().all()) {
        if (output->wlr()->enabled) {
          targets.push_back(output);
        }
      }
    }
    if (targets.empty()) {
      return reject("no enabled outputs");
    }

    auto pending = std::make_unique<Pending>();
    pending->requireConfirmation = request ? request->confirm : settings.confirmRegion;
    pending->live = (region || mode == Mode::PickOutput) && !(request ? request->freeze : settings.freezeScreen);
    pending->copy = copy;
    pending->lockScreen = locked;
    pending->mode = mode;
    pending->command = arg->pipe;
    auto& job = pending->job;
    job.raw = request != nullptr;
    job.separate = mode == Mode::Outputs;
    if (targets.size() > UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS || path.size() >= sizeof(job.path)) {
      return reject("too many outputs or screenshot path too long");
    }
    job.when = when;
    job.software = wlr_renderer_get_drm_fd(server.renderer()) < 0;
    std::memcpy(job.path, path.c_str(), path.size() + 1);
    auto& buffers = pending->buffers;
    buffers.reserve(targets.size() + 1);
    int64_t left = INT32_MAX, top = INT32_MAX, right = INT32_MIN, bottom = INT32_MIN;
    for (auto* output : targets) {
      if (output == nullptr || output->sceneOutput() == nullptr) {
        return reject("unknown or unavailable output");
      }
      auto& frame = job.frames[job.count++];
      if (pending->live) {
        frame.box = Pending::outputBox(*output);
      } else if (!pending->snapshot(*output, root, frame)) {
        return reject(pending->pixels > kMaxPixels ? "screenshot is too large" : "could not render screenshot");
      }
      frame.scale = output->wlr()->scale;
      if (mode == Mode::Outputs || mode == Mode::PickOutput) {
        pending->outputs.push_back({output->wlr()->name, frame.dma.width, frame.dma.height});
      }
      left = std::min<int64_t>(left, frame.box.x);
      top = std::min<int64_t>(top, frame.box.y);
      right = std::max(right, static_cast<int64_t>(frame.box.x) + frame.box.width);
      bottom = std::max(bottom, static_cast<int64_t>(frame.box.y) + frame.box.height);
    }

    if (right - left > kMaxPixels || bottom - top > kMaxPixels || right > INT32_MAX || bottom > INT32_MAX) {
      return reject("screenshot bounds are too large");
    }
    const wlr_box bounds{
        static_cast<int>(left), static_cast<int>(top), static_cast<int>(right - left), static_cast<int>(bottom - top)
    };
    if (!locked && !pending->live && request && mode != Mode::PickColor) {
      pending->freezePointer(server);
    }
    if (mode == Mode::Outputs) {
      const auto* cursor = server.cursor()->wlr();
      for (size_t i = 0; i < job.count; ++i) {
        const auto& frame = job.frames[i];
        if (wlr_box_contains_point(&frame.box, cursor->x, cursor->y)) {
          job.width = frame.dma.width;
          job.height = frame.dma.height;
          job.pointer.frame = static_cast<uint32_t>(i);
          pending->placePointer(frame.box.x, frame.box.y, frame.scale);
          break;
        }
      }
      return submit(std::move(pending)) || reject("could not submit screenshot");
    }
    if (interactive) {
      pending->selection.bounds = bounds;
      if (region) {
        pending->configureRegion(settings, request);
      }
      if (mode == Mode::PickColor) {
        pending->controls.emplace<ColorPickerOverlay>();
      }
      if (!pending->overlay.create(server.sceneRoots().tree(SceneRoot::Overlays))
          || !std::visit([&](auto& controls) { return controls.create(pending->overlay); }, pending->controls)) {
        return reject("could not create selection");
      }
      for (size_t i = 0; !pending->live && i < job.count; ++i) {
        if (!pending->overlay.addOutput(buffers[i].get(), job.frames[i].box)) {
          return reject("could not display frozen output");
        }
      }
      m_selection = std::move(pending);
      if (m_idle) {
        wl_event_source_timer_update(m_idle, 0);
      }
      // Keep the activation frame, but let the press owner finish on the live desktop (render/screenshot_region).
      m_waitingForRelease = input == Cursor::SelectionInput::WaitForRelease;
      if (m_waitingForRelease) {
        m_selection->overlay.setVisible(false);
      } else {
        server.cursor()->beginSelection();
      }
      return true;
    }
    if (job.count == 1) {
      auto& frame = job.frames.front();
      job.width = frame.dma.width;
      job.height = frame.dma.height;
      pending->placePointer(windowPosition.x + frame.box.x, windowPosition.y + frame.box.y, frame.scale);
      frame.box = {0, 0, job.width, job.height};
    } else if (!pending->crop(bounds)) {
      return reject("screenshot bounds are too large");
    }
    return submit(std::move(pending)) || reject("could not submit screenshot");
  }

  bool Screenshots::submit(std::unique_ptr<Pending> pending) {
    if (m_resultFd >= 0) {
      m_queued = std::move(pending);
      return true;
    }
    return encode(*pending);
  }

  bool Screenshots::encode(Pending& pending) {
    auto& job = pending.job;
    if (job.pointer.width > 0) {
      job.pointer.fd = memfd_create("umbriel-pointer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
      if (job.pointer.fd < 0) {
        return false;
      }
    }
    m_pointer = job.pointer;
    m_resultFd = memfd_create("umbriel-screenshot", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (m_resultFd < 0 || (m_socket < 0 && !start(*m_server)) || !transfer(m_socket, job, m_resultFd, true)) {
      cancel();
      return false;
    }
    m_copy = pending.copy;
    m_command = pending.command;
    m_delegated = job.raw;
    m_action = pending.action;
    m_lockScreen = pending.lockScreen;
    m_frames.clear();
    if (job.separate) {
      m_frames = std::move(pending.outputs);
    } else if (job.raw) {
      m_frames.push_back({{}, job.width, job.height});
    }
    wl_event_source_timer_update(m_idle, 0);
    return true;
  }

  void Screenshots::clearSelection() {
    m_selection.reset();
    if (m_idle && m_resultFd < 0) {
      wl_event_source_timer_update(m_idle, 30000);
    }
    if (!std::exchange(m_waitingForRelease, false) && !m_server->sessionState().stopping()) {
      m_server->cursor()->updateRegionCursor();
    }
  }

  void Screenshots::resumeSelection() {
    if (!m_waitingForRelease) {
      return;
    }
    const auto input = m_server->cursor()->selectionInput();
    if (input == Cursor::SelectionInput::Blocked || !captureAvailable(*m_server) || m_server->sessionState().hidden()) {
      cancelSelection();
    } else if (input == Cursor::SelectionInput::Ready) {
      m_waitingForRelease = false;
      m_selection->overlay.setVisible(true);
      m_server->cursor()->beginSelection();
    }
  }

  bool Screenshots::cancelWaitingSelection() {
    if (!m_waitingForRelease) {
      return false;
    }
    cancelSelection();
    return true;
  }

  void Screenshots::cancelSelection() {
    if (!m_selection) {
      return;
    }
    if (m_selection->job.raw) {
      m_protocol.cancelled();
    }
    clearSelection();
  }

  void Screenshots::confirm(Action action) {
    if (!m_selection || wlr_box_empty(&m_selection->selection.box)) {
      return;
    }
    if (m_server->lock().session()
        || m_server->sessionState().hidden()
        || !outputFrameAllowed(m_server->sessionState().stopping(), m_server->session())) {
      cancelSelection();
      return;
    }
    if (m_selection->job.raw && m_selection->mode == Mode::Image) {
      m_protocol.region(m_selection->selection.box);
    }
    auto pending = std::move(m_selection);
    pending->overlay.setVisible(false);
    clearSelection();
    if (pending->mode == Mode::PickColor) {
      if (pending->color) {
        m_protocol.color(*pending->color);
      } else {
        m_protocol.failed();
      }
      return;
    }
    if (pending->job.raw) {
      pending->action = action;
    } else if (action == Action::Copy) {
      pending->copy = true;
      pending->job.path[0] = '\0';
    }
    const bool delegated = pending->job.raw;
    const auto fail = [&] {
      if (delegated) {
        m_protocol.failed();
      }
      kLog.error("could not submit selection");
    };
    if (pending->mode == Mode::PickOutput) {
      auto& job = pending->job;
      auto& frame = job.frames.front();
      frame = job.frames[pending->selected];
      job.count = 1;
      if (pending->live) {
        auto* output = m_server->desktopOutputs().named(pending->outputs[pending->selected].output);
        if (!output || !output->sceneOutput() || !pending->snapshot(*output, nullptr, frame)) {
          fail();
          return;
        }
        if (delegated) {
          pending->freezePointer(*m_server);
        }
      }
      job.width = frame.dma.width;
      job.height = frame.dma.height;
      pending->placePointer(frame.box.x, frame.box.y, frame.scale);
      frame.box = {0, 0, job.width, job.height};
      if (!submit(std::move(pending))) {
        fail();
      }
      return;
    }
    // Restore the ordinary pointer before sampling the live scene.
    const bool ready = !pending->live || pending->captureLive(*m_server);
    if (ready && pending->live && delegated) {
      pending->freezePointer(*m_server);
    }
    if (!ready || !pending->crop(pending->selection.box) || !submit(std::move(pending))) {
      fail();
    }
  }

  void Screenshots::key(uint32_t key, uint32_t modifiers) {
    auto& selection = m_selection->selection;
    switch (key) {
    case XKB_KEY_Escape:
      if (m_selection->job.raw && m_selection->mode == Mode::Image) {
        m_protocol.region(selection.box);
      }
      cancelSelection();
      return;
    case XKB_KEY_space:
      if (m_selection->modifier == RegionModifier::Space) {
        break;
      }
      [[fallthrough]];
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      confirm();
      return;
    case XKB_KEY_c:
    case XKB_KEY_C:
      if ((modifiers & WLR_MODIFIER_CTRL) && m_selection->shortcuts().copy) {
        confirm(Action::Copy);
      }
      return;
    case XKB_KEY_s:
    case XKB_KEY_S:
      if ((modifiers & WLR_MODIFIER_CTRL) && m_selection->shortcuts().save) {
        confirm(Action::Save);
      }
      return;
    case XKB_KEY_a:
    case XKB_KEY_A:
      if (m_selection->mode == Mode::Image && (modifiers & WLR_MODIFIER_CTRL)) {
        selection.endDrag();
        selection.box = selection.bounds;
      }
      break;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
    case XKB_KEY_Up:
    case XKB_KEY_Down:
      if (!selection.dragging() && !wlr_box_empty(&selection.box)) {
        const int step = modifiers & WLR_MODIFIER_SHIFT ? 10 : 1;
        const int dx = ((key == XKB_KEY_Right) - (key == XKB_KEY_Left)) * step;
        const int dy = ((key == XKB_KEY_Down) - (key == XKB_KEY_Up)) * step;
        if (m_selection->mode == Mode::PickColor) {
          const auto& dma = m_selection->job.frames[m_selection->selected].dma;
          m_selection->sampleX = std::clamp(m_selection->sampleX + dx, 0, dma.width - 1);
          m_selection->sampleY = std::clamp(m_selection->sampleY + dy, 0, dma.height - 1);
        } else if (m_selection->mode == Mode::Image) {
          selection.move(dx, dy);
        }
      }
      break;
    default:
      return;
    }
    m_server->cursor()->updateRegionCursor();
  }

  void Screenshots::finishDrag() {
    auto& selection = m_selection->selection;
    selection.endDrag();
    if (!m_selection->requireConfirmation && !wlr_box_empty(&selection.box)) {
      confirm();
      return;
    }
    m_server->cursor()->updateRegionCursor();
  }

  void Screenshots::spaceReleased() {
    if (m_selection->modifier != RegionModifier::Space
        || m_selection->modifierState(*m_server) == RegionSelection::Modifier::Held) {
      return;
    }
    // Let go of a move or resize without ending a new selection drawn with the left button.
    if (m_selection->selection.adjusting()) {
      finishDrag();
    } else {
      m_server->cursor()->updateRegionCursor();
    }
  }

  void Screenshots::button(uint32_t button, bool pressed) {
    const bool right = button == BTN_RIGHT;
    if (pressed && right && m_selection->modifier == RegionModifier::None) {
      if (m_selection->job.raw && m_selection->mode == Mode::Image) {
        m_protocol.region(m_selection->selection.box);
      }
      cancelSelection();
      return;
    }
    if (button != BTN_LEFT && !right) {
      return;
    }
    if (m_selection->mode != Mode::Image) {
      if (pressed) {
        motion();
        confirm();
      }
      return;
    }
    auto* cursor = m_server->cursor()->wlr();
    auto& selection = m_selection->selection;
    if (pressed) {
      selection.press(
          static_cast<int>(std::round(cursor->x)), static_cast<int>(std::round(cursor->y)),
          m_selection->modifierState(*m_server), right
      );
      m_server->cursor()->updateRegionCursor();
    } else if (selection.draggingWith(right)) {
      finishDrag();
    }
  }

  void Screenshots::axis(double delta) {
    auto& pick = *m_selection;
    if (pick.mode != Mode::PickColor) {
      return;
    }
    // Accumulate smooth touchpad motion as well as discrete wheel steps.
    pick.scroll += delta;
    if (std::abs(pick.scroll) >= 10.0) {
      pick.zoom = std::clamp(pick.zoom + (pick.scroll < 0 ? 4 : -4), 4, 28);
      pick.scroll = 0;
      m_server->cursor()->updateRegionCursor();
    }
  }

  const char* Screenshots::motion() {
    auto* cursor = m_server->cursor()->wlr();
    const int x = static_cast<int>(std::round(cursor->x));
    const int y = static_cast<int>(std::round(cursor->y));
    auto& selection = m_selection->selection;
    selection.motion(x, y);
    const auto& job = m_selection->job;
    const auto frames = std::span(job.frames).first(job.count);
    const auto it = std::ranges::find_if(frames, [cursor](const Frame& f) {
      return wlr_box_contains_point(&f.box, cursor->x, cursor->y);
    });
    const auto& output = it == frames.end() ? frames.front() : *it;
    if (m_selection->mode != Mode::Image) {
      if (it == frames.end()) {
        selection.box = {};
        return "crosshair";
      }
      auto& pick = *m_selection;
      const auto index = static_cast<size_t>(it - frames.begin());
      if (index != pick.selected) {
        pick.tile.reset();
        pick.pointerX = pick.pointerY = -1;
        pick.selected = index;
      }
      selection.box = output.box;
      if (pick.mode == Mode::PickOutput) {
        std::get<RegionOverlay>(pick.controls)
            .update(
                pick.overlay,
                {.bounds = selection.bounds,
                 .selection = output.box,
                 .output = output.box,
                 .scale = output.scale,
                 .labelOutput = output.box,
                 .selectionScale = output.scale,
                 .pickOutput = true}
            );
        return "pointer";
      }
      const auto& box = output.box;
      const int nativeX = static_cast<int>((cursor->x - box.x) * output.dma.width / box.width);
      const int nativeY = static_cast<int>((cursor->y - box.y) * output.dma.height / box.height);
      // Apply native pointer deltas to the nudged position until the output changes.
      pick.sampleX =
          std::clamp(pick.pointerX < 0 ? nativeX : pick.sampleX + nativeX - pick.pointerX, 0, output.dma.width - 1);
      pick.sampleY =
          std::clamp(pick.pointerY < 0 ? nativeY : pick.sampleY + nativeY - pick.pointerY, 0, output.dma.height - 1);
      pick.pointerX = nativeX;
      pick.pointerY = nativeY;
      pick.color = pick.sample(m_server->renderer());
      std::get<ColorPickerOverlay>(pick.controls)
          .magnify(
              pick.overlay, pick.buffers[pick.selected].get(), box, output.scale, pick.sampleX, pick.sampleY, pick.zoom,
              pick.color
          );
      return "";
    }
    // The size stays with the selection when the pointer is on an output the selection does not touch.
    const auto touches = [&selection](const Frame& frame) {
      wlr_box hit{};
      return wlr_box_intersection(&hit, &selection.box, &frame.box);
    };
    const auto touched = touches(output) ? frames.end() : std::ranges::find_if(frames, touches);
    const auto& labelOutput = touched == frames.end() ? output : *touched;
    const bool showConfirmHint = m_selection->requireConfirmation || !selection.dragging();
    std::get<RegionOverlay>(m_selection->controls)
        .update(
            m_selection->overlay,
            {.bounds = selection.bounds,
             .selection = selection.box,
             .output = output.box,
             .scale = output.scale,
             .labelOutput = labelOutput.box,
             .selectionScale = m_selection->scaleFor(selection.box),
             .confirm = showConfirmHint,
             .shortcuts = m_selection->shortcuts()}
        );
    return selection.cursor(x, y, m_selection->modifierState(*m_server));
  }

  void Screenshots::finish() {
    Result result{};
    if (m_resultFd < 0) {
      cancel();
      return;
    }
    if (recv(m_socket, &result, sizeof(result), MSG_DONTWAIT) != sizeof(result) || lseek(m_resultFd, 0, SEEK_SET) < 0) {
      kLog.error("screenshot encoding failed");
      cancel();
      return;
    }
    if (result == Result::SaveFailed) {
      kLog.error("could not save screenshot");
    }
    const bool available = captureAvailable(*m_server);
    if (available && m_lockScreen == m_server->sessionState().hidden()) {
      if (m_delegated) {
        m_protocol.image(m_resultFd, m_frames, m_pointer, m_action);
      } else if (!m_command.empty()) {
        m_server->launcher().spawn({.command = m_command.c_str(), .activationToken = true, .stdinFd = m_resultFd});
      } else if (m_copy) {
        setClipboard(*m_server, std::exchange(m_resultFd, -1));
      }
    } else if (m_delegated) {
      m_protocol.cancelled();
    }
    m_delegated = false;
    if (m_pointer.fd >= 0) {
      close(std::exchange(m_pointer.fd, -1));
    }
    if (m_resultFd >= 0) {
      close(std::exchange(m_resultFd, -1));
    }
    m_command.clear();
    if (auto next = std::move(m_queued)) {
      if (available && next->lockScreen == m_server->sessionState().hidden() && encode(*next)) {
        return;
      }
      if (next->job.raw) {
        m_protocol.failed();
      }
    }
    if (m_idle && !m_selection) {
      wl_event_source_timer_update(m_idle, 30000);
    }
  }

  void Screenshots::cancelRequest() {
    // Disconnecting a shell must leave an independent shortcut's frame and destination intact.
    if (m_selection && m_selection->job.raw) {
      cancelSelection();
    } else if (m_queued && m_queued->job.raw) {
      m_queued.reset();
    } else {
      m_delegated = false;
    }
  }

  void Screenshots::cancel() {
    cancelSelection();
    if (m_delegated || (m_queued && m_queued->job.raw)) {
      m_protocol.failed();
    }
    m_queued.reset();
    m_delegated = false;
    if (m_ready != nullptr) {
      wl_event_source_remove(std::exchange(m_ready, nullptr));
    }
    if (m_idle != nullptr) {
      wl_event_source_remove(std::exchange(m_idle, nullptr));
    }
    if (m_socket >= 0) {
      close(std::exchange(m_socket, -1));
    }
    if (m_pointer.fd >= 0) {
      close(std::exchange(m_pointer.fd, -1));
    }
    if (m_resultFd >= 0) {
      close(std::exchange(m_resultFd, -1));
    }
    m_command.clear();
  }

} // namespace umbriel
