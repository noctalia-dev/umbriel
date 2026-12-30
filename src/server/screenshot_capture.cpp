#include "server/screenshot_capture.h"

#include "output/output.h"
#include "scene/capture_output.h"

#include <algorithm>
#include <cmath>

namespace umbriel {
  ScreenshotCapture::ScreenshotCapture() { m_job.when = std::time(nullptr); }

  wlr_box ScreenshotCapture::outputBox(const DesktopOutput& output) {
    auto* scene = output.sceneOutput();
    wlr_box box{scene->x, scene->y, 0, 0};
    wlr_output_effective_resolution(output.wlr(), &box.width, &box.height);
    return box;
  }

  ScreenshotFrame& ScreenshotCapture::add(const DesktopOutput& output) {
    auto& frame = m_job.frames[m_job.count++];
    frame.scale = output.wlr()->scale;
    m_outputs.resize(m_job.count);
    m_outputs.back() = output.wlr()->name;
    return frame;
  }

  bool ScreenshotCapture::render(DesktopOutput& output, wlr_scene_node* root) {
    if (m_job.count >= UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS) {
      return false;
    }
    auto& frame = add(output);
    wlr_scene_output_state_options options{};
    if (root == nullptr) {
      Output::from(&output)->applyWorkspaceReveal(options);
    }
    auto& buffer = m_pictures.emplace_back(
        umbrielfx_scene_snapshot(output.sceneOutput(), root, &options, &frame.box), wlr_buffer_drop
    );
    if (!buffer || !wlr_buffer_get_dmabuf(buffer.get(), &frame.dma)) {
      return false;
    }
    m_pixels += static_cast<int64_t>(frame.dma.width) * frame.dma.height;
    return !tooLarge();
  }

  void ScreenshotCapture::place(const DesktopOutput& output) { add(output).box = outputBox(output); }

  void ScreenshotCapture::freezePointer(const wlr_output& output, const wlr_cursor& cursor) {
    wlr_output_cursor* sprite = nullptr;
    wl_list_for_each(sprite, &output.cursors, link) {
      if (!sprite->visible || !sprite->enabled || sprite->texture == nullptr) {
        continue;
      }
      // Keep the cursor image and hotspot from the same instant as the captured scene.
      m_pointer.reset(umbrielfx_cursor_snapshot(sprite));
      if (m_pointer && wlr_buffer_get_dmabuf(m_pointer.get(), &m_pointerDma)) {
        const double scale = output.scale;
        m_pointerBox = {
            cursor.x - sprite->hotspot_x / scale, cursor.y - sprite->hotspot_y / scale, sprite->width / scale,
            sprite->height / scale
        };
      }
      return;
    }
  }

  void ScreenshotCapture::placePointer(double x, double y, double scale) {
    if (m_pointerBox.width == 0) {
      return;
    }
    const double left = std::round((m_pointerBox.x - x) * scale);
    const double top = std::round((m_pointerBox.y - y) * scale);
    const double width = std::round(m_pointerBox.width * scale);
    const double height = std::round(m_pointerBox.height * scale);
    if (width < 1
        || height < 1
        || width > 1024
        || height > 1024
        || left >= m_job.width
        || top >= m_job.height
        || left + width <= 0
        || top + height <= 0) {
      return;
    }
    m_job.pointer.x = static_cast<int>(left);
    m_job.pointer.y = static_cast<int>(top);
    m_job.pointer.width = static_cast<int>(width);
    m_job.pointer.height = static_cast<int>(height);
    m_job.frames[m_job.count].dma = m_pointerDma;
  }

  void ScreenshotCapture::keepOnly(size_t frame) {
    m_job.frames.front() = m_job.frames[frame];
    m_job.count = 1;
  }

  void ScreenshotCapture::composeFrame(const wlr_fbox& origin) {
    auto& frame = m_job.frames.front();
    m_job.width = frame.dma.width;
    m_job.height = frame.dma.height;
    placePointer(origin.x + frame.box.x, origin.y + frame.box.y, frame.scale);
    frame.box = {0, 0, m_job.width, m_job.height};
  }

  void ScreenshotCapture::composeSeparately(const wlr_cursor& cursor) {
    m_job.format = ScreenshotJob::Format::RgbaPerFrame;
    for (size_t i = 0; i < m_job.count; ++i) {
      const auto& frame = m_job.frames[i];
      if (wlr_box_contains_point(&frame.box, cursor.x, cursor.y)) {
        m_job.width = frame.dma.width;
        m_job.height = frame.dma.height;
        m_job.pointer.frame = static_cast<uint32_t>(i);
        placePointer(frame.box.x, frame.box.y, frame.scale);
        break;
      }
    }
  }

  bool ScreenshotCapture::composeArea(const wlr_box& area) {
    const auto scale = captureScale(frames(), area);
    const double width = std::round(area.width * scale);
    const double height = std::round(area.height * scale);
    if (width < 1 || height < 1 || width * height > kMaxPixels) {
      return false;
    }
    m_job.width = static_cast<int>(width);
    m_job.height = static_cast<int>(height);
    size_t count = 0;
    for (auto frame : frames()) {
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
      m_job.frames[count++] = frame;
    }
    m_job.count = count;
    placePointer(area.x, area.y, scale);
    return count > 0;
  }

  std::vector<ScreenshotImageSize> ScreenshotCapture::imageSizes() const {
    if (m_job.format != ScreenshotJob::Format::RgbaPerFrame) {
      return {{{}, m_job.width, m_job.height}};
    }
    std::vector<ScreenshotImageSize> sizes;
    sizes.reserve(m_job.count);
    for (size_t i = 0; i < m_job.count; ++i) {
      const auto& dma = m_job.frames[i].dma;
      sizes.push_back({m_outputs[i], dma.width, dma.height});
    }
    return sizes;
  }
} // namespace umbriel
