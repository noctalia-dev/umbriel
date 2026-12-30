#pragma once

#include "input/input_capture_permissions.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct wl_client;

namespace umbriel {

  // What a session asks to capture, and on whose behalf.
  struct CaptureRequest {
    wl_client* client = nullptr;
    std::string application;
    // Names one run of the application. A grant that lasts as long as the application is bound to it.
    std::string applicationInstance;
    uint32_t capabilities = 0;
    uint32_t persistMode = 0;
  };

  // Who may capture input: asks the user, and keeps the grants the user wants remembered.
  class CaptureApprovals {
  public:
    struct Hooks {
      // Asks the user. The answer arrives through InputCapture::authorizeSession().
      std::function<void(uint64_t session, std::string_view application, uint32_t persistMode)> ask;
      // The question for a session is moot.
      std::function<void(uint64_t session)> withdraw;
    };
    struct Approval {
      InputCaptureGrant grant;
      // Who holds the grant; see peer().
      uint64_t peer = 0;
    };

    CaptureApprovals();
    ~CaptureApprovals();

    CaptureApprovals(const CaptureApprovals&) = delete;
    CaptureApprovals& operator=(const CaptureApprovals&) = delete;

    void start(Hooks hooks) { m_hooks = std::move(hooks); }
    // Forgets every client, and with them the grants that last only as long as they do.
    void stop();

    void ask(uint64_t session, const CaptureRequest& request);
    void withdraw(uint64_t session);

    // Identifies a client, or with a scope one application instance behind it, as the holder of temporary grants.
    // 0 when it has none and `create` is false.
    uint64_t peer(wl_client* client, const std::string& scope = {}, bool create = true);
    // Ends the grants of one application instance. Returns the peer that held them, 0 for an unknown one.
    uint64_t expireScope(wl_client* client, const std::string& scope);

    // Trades a token from an earlier grant for a new one.
    std::optional<Approval> restore(const CaptureRequest& request, std::string_view token);
    // Remembers that the user approved this request.
    std::optional<Approval> remember(const CaptureRequest& request);

    std::vector<InputCapturePermission> permissions() { return m_store.list(); }
    [[nodiscard]] bool revoke(std::string_view id) { return m_store.revoke(id); }

  private:
    struct Client;

    void forgetScope(wl_client* client, const std::string& scope);

    Hooks m_hooks;
    InputCapturePermissions m_store{InputCapturePermissions::defaultPath()};
    uint64_t m_lastPeer = 0;
    std::unordered_map<wl_client*, std::unique_ptr<Client>> m_clients;
  };

} // namespace umbriel
