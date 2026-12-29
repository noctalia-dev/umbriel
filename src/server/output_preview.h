#pragma once

#include <cstdint>
#include <memory>
#include <nlohmann/json_fwd.hpp>

namespace umbriel {
  class Server;

  class OutputPreview {
  public:
    explicit OutputPreview(Server& server);
    ~OutputPreview();

    bool active() const { return m_pending != nullptr; }
    uint64_t activeId() const;
    nlohmann::json start(const nlohmann::json& request);
    nlohmann::json finish(const nlohmann::json& request, bool confirm);
    bool cancel();

  private:
    struct Pending;
    Server& m_server;
    std::unique_ptr<Pending> m_pending;
    uint64_t m_nextId = 0;
    uint64_t m_failedRestoreId = 0;
    static int onTimeout(void* data);
    void clear();
  };
} // namespace umbriel
