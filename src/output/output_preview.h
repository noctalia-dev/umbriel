#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>

namespace umbriel {
  class OutputTopology;
  struct ConfigReloadResult;

  // A display change shown for a limited time. It is written to the configuration only once it is confirmed, and is
  // reverted when nobody does.
  class OutputPreview {
  public:
    struct Hooks {
      // Drives every output to its staged state. False when one refused it.
      std::function<bool()> apply;
      // The previewed outputs are now the configured ones.
      std::function<void(const ConfigReloadResult&)> accept;
    };
    struct Started {
      uint64_t id = 0;
      int timeoutMs = 0;
    };
    using Result = std::expected<void, std::string>;

    OutputPreview(const OutputTopology& topology, Hooks hooks);
    ~OutputPreview();

    OutputPreview(const OutputPreview&) = delete;
    OutputPreview& operator=(const OutputPreview&) = delete;

    bool active() const { return m_pending != nullptr; }
    uint64_t activeId() const;
    // `changes` is a batch of configuration overrides that only touches displays.
    std::expected<Started, std::string> start(const nlohmann::json& changes);
    Result confirm(uint64_t id);
    Result revert(uint64_t id);
    // Reverts a preview in progress. False when the previous state could not be restored.
    bool cancel();
    // Forgets it without touching the outputs, which are about to go.
    void abandon();
#ifdef UMBRIEL_HARNESS
    // How long the next previews last. 0 is over at once and leaves the revert to whoever asks.
    void setTimeoutForTest(int ms) { m_timeoutMs = ms; }
#endif

  private:
    struct Pending;

    static int onTimeout(void* data);
    // Why `id` is not the preview in progress, if it is not.
    Result find(uint64_t id) const;
    void clear();

    const OutputTopology& m_topology;
    Hooks m_hooks;
    std::unique_ptr<Pending> m_pending;
    int m_timeoutMs = 15000;
    uint64_t m_nextId = 0;
    uint64_t m_failedRestoreId = 0;
  };
} // namespace umbriel
