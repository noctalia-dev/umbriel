#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>

struct wl_event_loop;

namespace umbriel {
  class OutputTopology;
  struct ConfigReloadResult;

  class OutputPreview {
  public:
    struct Hooks {
      // Drives every output to its staged state. False when one refused it.
      std::function<bool()> apply;
      // The previewed outputs are now the configured ones.
      std::function<void(const ConfigReloadResult&)> accept;
    };

    OutputPreview(const OutputTopology& topology, wl_event_loop* loop, Hooks hooks);
    ~OutputPreview();

    bool active() const { return m_pending != nullptr; }
    uint64_t activeId() const;
    nlohmann::json start(const nlohmann::json& request);
    nlohmann::json finish(const nlohmann::json& request, bool confirm);
    bool cancel();

  private:
    struct Pending;
    const OutputTopology& m_topology;
    wl_event_loop* m_loop;
    Hooks m_hooks;
    std::unique_ptr<Pending> m_pending;
    uint64_t m_nextId = 0;
    uint64_t m_failedRestoreId = 0;
    static int onTimeout(void* data);
    void clear();
  };
} // namespace umbriel
