#pragma once

#include "server/screenshot_job.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct wlr_cursor;

namespace umbriel {
  class DesktopOutput;

  // The size of one image a client receives. The output is only named when every output has its own.
  struct ScreenshotImageSize {
    std::string output;
    int width, height;
  };

  // The rendered frames of one screenshot, in the order they were added, and how they make up its image.
  class ScreenshotCapture {
  public:
    // Pixels of all frames together, and of the image.
    static constexpr int64_t kMaxPixels = 64 * 1024 * 1024;

    ScreenshotCapture();

    // Adds a picture of the output, or of only `root` on it.
    [[nodiscard]] bool render(DesktopOutput& output, wlr_scene_node* root = nullptr);
    // Adds an output that is not rendered yet.
    void place(const DesktopOutput& output);
    // Drops the placed outputs so that their pictures can be rendered.
    void restart() { m_job.count = 0; }
    // Drops every other frame.
    void keepOnly(size_t frame);
    bool tooLarge() const { return m_pixels > kMaxPixels; }

    std::span<const ScreenshotFrame> frames() const { return std::span(m_job.frames).first(m_job.count); }
    // Null for a frame that is not rendered.
    wlr_buffer* picture(size_t frame) const { return frame < m_pictures.size() ? m_pictures[frame].get() : nullptr; }
    const std::string& outputName(size_t frame) const { return m_outputs[frame]; }

    // Keeps the pointer image shown on `output`, for a client to draw over the image.
    void freezePointer(const wlr_output& output, const wlr_cursor& cursor);

    // One of these completes the image.
    // The first frame alone. `origin` is where its content starts on the desktop when the frame does not say.
    void composeFrame(const wlr_fbox& origin = {});
    // The part of the desktop in `area`.
    [[nodiscard]] bool composeArea(const wlr_box& area);
    // Every frame apart, with the pointer on the one under it.
    void composeSeparately(const wlr_cursor& cursor);

    void setTime(time_t when) { m_job.when = when; }
    ScreenshotJob& job() { return m_job; }
    std::vector<ScreenshotImageSize> imageSizes() const;

    static wlr_box outputBox(const DesktopOutput& output);

  private:
    ScreenshotFrame& add(const DesktopOutput& output);
    void placePointer(double x, double y, double scale);

    using Buffer = std::unique_ptr<wlr_buffer, decltype(&wlr_buffer_drop)>;

    ScreenshotJob m_job{};
    std::vector<Buffer> m_pictures;
    std::vector<std::string> m_outputs;
    Buffer m_pointer{nullptr, wlr_buffer_drop};
    wlr_fbox m_pointerBox{};
    wlr_dmabuf_attributes m_pointerDma{};
    int64_t m_pixels = 0;
  };
} // namespace umbriel
