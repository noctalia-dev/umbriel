#pragma once

#include "wlr.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>

extern "C" {
#include <wlr/render/dmabuf.h>
}

namespace umbriel {
  struct ScreenshotFrame {
    wlr_dmabuf_attributes dma;
    wlr_box box;
    double scale;
  };

  // The pointer image over a capture, in pixels of the frame it is over.
  struct ScreenshotPointer {
    int fd = -1;
    uint32_t frame = 0;
    int x = 0, y = 0, width = 0, height = 0;
  };

  // A single sequenced packet owns the whole capture, including a descriptor
  // for the result and one for each image plane. Only our worker receives it.
  struct ScreenshotJob {
    enum class Format : uint8_t {
      Png,
      Rgba,
      // Every frame at its own size, one after the other.
      RgbaPerFrame,
    };

    // A cursor, if present, follows the desktop frames and is never part of their composition.
    std::array<ScreenshotFrame, UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS + 1> frames;
    ScreenshotPointer pointer;
    size_t count;
    int width, height;
    time_t when;
    bool software;
    Format format;
    // Where to save the PNG, a strftime pattern. Empty saves nothing.
    char path[4096];
  };

  enum class ScreenshotJobResult : uint8_t { Ready, SaveFailed };

  // One packet over the socket between the compositor and its worker, with the descriptors attached.
  [[nodiscard]] bool sendScreenshotJob(int socket, ScreenshotJob& job, int image);
  [[nodiscard]] bool receiveScreenshotJob(int socket, ScreenshotJob& job, int& image);
} // namespace umbriel
