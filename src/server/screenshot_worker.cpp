#include "server/screenshot_worker.h"

#include "core/file_transfer.h"
#include "scene/dmabuf_readback.h"
#include "server/screenshot_job.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <png.h>
#include <span>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace umbriel {
  namespace {
    CairoSurface compose(wlr_renderer* renderer, std::span<ScreenshotFrame> frames, int width, int height) {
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
        return readDmabuf(renderer, frames.front().dma, {-placement.x, -placement.y, width, height});
      }
      CairoSurface surface(cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height), cairo_surface_destroy);
      std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(cairo_create(surface.get()), cairo_destroy);
      for (auto& frame : frames) {
        const auto& box = frame.box;
        auto image = readDmabuf(renderer, frame.dma, {0, 0, frame.dma.width, frame.dma.height});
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
        const bool sent = sendFile(png, file);
        if (close(file) != 0 || !sent) {
          unlink(candidate.c_str());
          return false;
        }
        return true;
      }
      return false;
    }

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

    bool writePointer(wlr_renderer* renderer, wlr_dmabuf_attributes& dma, const ScreenshotPointer& pointer) {
      auto image = readDmabuf(renderer, dma, {0, 0, dma.width, dma.height}, true);
      wlr_dmabuf_attributes_finish(&dma);
      if (!image) {
        return false;
      }
      if (pointer.width != cairo_image_surface_get_width(image.get())
          || pointer.height != cairo_image_surface_get_height(image.get())) {
        CairoSurface scaled(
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

    bool deliver(wlr_renderer* renderer, ScreenshotJob& job, int png) {
      auto frames = std::span(job.frames).first(job.count);
      if (job.format == ScreenshotJob::Format::RgbaPerFrame) {
        // Keep native pixels and frame order, without scaling or allocating a desktop-sized canvas.
        for (auto& frame : frames) {
          auto& dma = frame.dma;
          auto image = readDmabuf(renderer, dma, {0, 0, dma.width, dma.height});
          wlr_dmabuf_attributes_finish(&dma);
          if (!image || !writeRgba(png, image.get(), false, &frame == &frames.back())) {
            return false;
          }
        }
        const ScreenshotJobResult result = ScreenshotJobResult::Ready;
        return (job.pointer.fd < 0 || writePointer(renderer, job.frames[job.count].dma, job.pointer))
            && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
      }
      CairoSurface surface = compose(renderer, frames, job.width, job.height);
      for (auto& frame : frames) {
        wlr_dmabuf_attributes_finish(&frame.dma);
      }
      if (!surface) {
        return false;
      }
      if (job.format == ScreenshotJob::Format::Rgba) {
        const ScreenshotJobResult result = ScreenshotJobResult::Ready;
        return (job.pointer.fd < 0 || writePointer(renderer, job.frames[job.count].dma, job.pointer))
            && writeRgba(png, surface.get(), false)
            && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
      }
      FILE* file = fdopen(png, "wb");
      if (file == nullptr || !encode(file, surface.get()) || fflush(file) != 0) {
        return false;
      }
      const ScreenshotJobResult result = job.path[0] == 0 || savePng(png, job.path, job.when)
          ? ScreenshotJobResult::Ready
          : ScreenshotJobResult::SaveFailed;
      return fclose(file) == 0 && send(STDIN_FILENO, &result, sizeof(result), MSG_NOSIGNAL) == sizeof(result);
    }
  } // namespace

  // The socket is private to the compositor and its child. A fresh process
  // gives the worker its own GL context, with no inherited driver state.
  int runScreenshotWorker() {
    std::unique_ptr<wlr_renderer, decltype(&wlr_renderer_destroy)> renderer(nullptr, wlr_renderer_destroy);
    ScreenshotJob job{};
    int png = -1;
    while (receiveScreenshotJob(STDIN_FILENO, job, png)) {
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
} // namespace umbriel
