#include "output/frame_benchmark.h"

#include "core/log.h"
#include "wlr.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>

namespace umbriel {
  namespace {
    constexpr Logger kLog("benchmark");
    int64_t nowNs() {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count();
    }
  } // namespace

  struct FrameBenchmark::Sample {
    wlr_scene_timer timer{};
    int64_t start = nowNs();
    int64_t build = 0;
    int64_t submit = 0;
    uint32_t sequence = 0;
    bool success = false;
    fx_renderer_stats memory{};
    ~Sample() { wlr_scene_timer_finish(&timer); }
  };

  FrameBenchmark::FrameBenchmark(wlr_renderer* renderer) : m_renderer(renderer) {}

  std::unique_ptr<FrameBenchmark> FrameBenchmark::create(wlr_renderer* renderer, std::string_view output) {
    const char* directory = std::getenv("UMBRIEL_BENCHMARK_DIR");
    if (directory == nullptr || *directory == '\0') {
      return nullptr;
    }
    auto result = std::unique_ptr<FrameBenchmark>(new FrameBenchmark(renderer));
    const char* stages = std::getenv("UMBRIEL_BENCHMARK_STAGES");
    fx_renderer_set_stage_profiling(renderer, stages != nullptr && std::string_view(stages) == "1");
    std::string name(output);
    for (char& c : name) {
      if (c == '/' || c == '\\' || c == '\n' || c == '\r') {
        c = '_';
      }
    }
    const auto root = std::filesystem::path(directory);
    result->m_frames = std::fopen((root / std::format("frames-{}.csv", name)).c_str(), "a");
    result->m_presents = std::fopen((root / std::format("presents-{}.csv", name)).c_str(), "a");
    if (result->m_frames == nullptr || result->m_presents == nullptr) {
      kLog.warn("cannot open benchmark files under {}", directory);
      return nullptr;
    }
    // Reconnected outputs append to the same file without repeating headers.
    if (std::ftell(result->m_frames) == 0) {
      std::fputs(
          "start_ns,commit_seq,cpu_build_ns,cpu_submit_ns,render_complete_ns,commit_ok,scratch_bytes,cache_bytes,"
          "allocations,stage_valid,backdrop_ns,blur_ns,material_ns,composite_ns,backdrop_calls,blur_calls,"
          "material_calls,composite_calls\n",
          result->m_frames
      );
    }
    if (std::ftell(result->m_presents) == 0) {
      std::fputs("received_ns,present_ns,commit_seq,sequence,refresh_ns,presented\n", result->m_presents);
    }
    kLog.info("recording {} frame diagnostics under {}", output, directory);
    return result;
  }

  FrameBenchmark::~FrameBenchmark() {
    collect(true);
    if (m_frames != nullptr) {
      std::fclose(m_frames);
    }
    if (m_presents != nullptr) {
      std::fclose(m_presents);
    }
  }

  wlr_scene_timer* FrameBenchmark::begin() {
    collect(false);
    m_pending.push_back(std::make_unique<Sample>());
    m_current = m_pending.back().get();
    return &m_current->timer;
  }

  void FrameBenchmark::built() { m_current->build = nowNs() - m_current->start; }

  void FrameBenchmark::submitted(uint32_t commitSequence, bool success) {
    m_current->submit = nowNs() - m_current->start - m_current->build;
    m_current->sequence = commitSequence;
    m_current->success = success;
    m_current->memory = fx_renderer_get_stats(m_renderer);
    m_current = nullptr;
  }

  void FrameBenchmark::presented(const wlr_output_event_present& event) {
    const int64_t when = static_cast<int64_t>(event.when.tv_sec) * 1'000'000'000 + event.when.tv_nsec;
    std::fprintf(
        m_presents, "%lld,%lld,%u,%llu,%d,%d\n", static_cast<long long>(nowNs()), static_cast<long long>(when),
        event.commit_seq, static_cast<unsigned long long>(event.seq), event.refresh, event.presented
    );
  }

  void FrameBenchmark::collect(bool all) {
    const int64_t cutoff = nowNs() - 250'000'000;
    while (!m_pending.empty() && (all || m_pending.size() >= 256 || m_pending.front()->start < cutoff)) {
      const auto sample = std::move(m_pending.front());
      m_pending.pop_front();
      // Unsupported, discarded or unavailable GPU queries stay missing (-1),
      // never masquerade as a zero-cost frame. The shared timer does not wait.
      const int64_t complete =
          sample->timer.render_timer != nullptr ? wlr_scene_timer_get_duration_ns(&sample->timer) : -1;
      fx_render_stage_times stages{};
      const bool stageValid = complete >= 0 && fx_render_timer_get_stage_times(sample->timer.render_timer, &stages);
      std::fprintf(
          m_frames, "%lld,%u,%lld,%lld,%lld,%d,%llu,%llu,%llu,%d", static_cast<long long>(sample->start),
          sample->sequence, static_cast<long long>(sample->build), static_cast<long long>(sample->submit),
          static_cast<long long>(complete), sample->success,
          static_cast<unsigned long long>(sample->memory.live_scratch_bytes),
          static_cast<unsigned long long>(sample->memory.live_cache_bytes),
          static_cast<unsigned long long>(sample->memory.alloc_count), stageValid
      );
      for (const auto ns : stages.nanoseconds) {
        std::fprintf(m_frames, ",%lld", stageValid ? static_cast<long long>(ns) : -1LL);
      }
      for (const auto calls : stages.calls) {
        std::fprintf(m_frames, ",%lld", stageValid ? static_cast<long long>(calls) : -1LL);
      }
      std::fputc('\n', m_frames);
    }
  }
} // namespace umbriel
