#pragma once

#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <string_view>

struct wlr_renderer;
struct wlr_scene_timer;
struct wlr_output_event_present;

namespace umbriel {

  // Optional file diagnostics. Reuses the scene's asynchronous timer and never
  // requests frames, waits for the GPU, or changes presentation policy.
  class FrameBenchmark {
  public:
    static std::unique_ptr<FrameBenchmark> create(wlr_renderer* renderer, std::string_view output);
    ~FrameBenchmark();
    wlr_scene_timer* begin();
    void built();
    void submitted(uint32_t commitSequence, bool success);
    void presented(const wlr_output_event_present& event);

  private:
    struct Sample;
    explicit FrameBenchmark(wlr_renderer* renderer);
    void collect(bool all);
    wlr_renderer* m_renderer;
    std::FILE* m_frames = nullptr;
    std::FILE* m_presents = nullptr;
    std::deque<std::unique_ptr<Sample>> m_pending;
    Sample* m_current = nullptr;
  };

} // namespace umbriel
