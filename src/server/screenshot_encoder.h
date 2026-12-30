#pragma once

#include "server/screenshot_job.h"

#include <functional>
#include <optional>
#include <utility>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {
  // The descriptors a job writes into. Closes what nobody took.
  class EncodedScreenshot {
  public:
    EncodedScreenshot(int image, const ScreenshotPointer& pointer) : m_image(image), m_pointer(pointer) {}
    ~EncodedScreenshot();
    EncodedScreenshot(EncodedScreenshot&& other) noexcept
        : m_image(std::exchange(other.m_image, -1)), m_pointer(std::exchange(other.m_pointer, {})) {}
    EncodedScreenshot(const EncodedScreenshot&) = delete;
    EncodedScreenshot& operator=(const EncodedScreenshot&) = delete;
    EncodedScreenshot& operator=(EncodedScreenshot&&) = delete;

    int image() const { return m_image; }
    [[nodiscard]] int takeImage() { return std::exchange(m_image, -1); }
    const ScreenshotPointer& pointer() const { return m_pointer; }

  private:
    int m_image;
    ScreenshotPointer m_pointer;
  };

  // Runs the worker process and its one job at a time.
  class ScreenshotEncoder {
  public:
    struct Hooks {
      std::function<void(EncodedScreenshot&)> finished;
      // The worker went away, with or without a job.
      std::function<void()> failed;
    };

    ScreenshotEncoder(wl_event_loop* loop, Hooks hooks);
    ~ScreenshotEncoder();

    ScreenshotEncoder(const ScreenshotEncoder&) = delete;
    ScreenshotEncoder& operator=(const ScreenshotEncoder&) = delete;

    bool busy() const { return m_current.has_value(); }
    // Only while not busy. `drm` is the renderer's device, negative for a software renderer.
    [[nodiscard]] bool submit(ScreenshotJob& job, int drm);
    // An idle worker exits after a while, unless a job is expected.
    void expectJob(bool expected);
    // Ends the worker and drops its job.
    void stop();

  private:
    bool start(int drm);
    void finish();
    void updateIdleTimer();

    wl_event_loop* m_loop;
    Hooks m_hooks;
    wl_event_source* m_ready = nullptr;
    wl_event_source* m_idle = nullptr;
    int m_socket = -1;
    bool m_jobExpected = false;
    std::optional<EncodedScreenshot> m_current;
  };
} // namespace umbriel
