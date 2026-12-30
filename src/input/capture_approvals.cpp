#include "input/capture_approvals.h"

#include <wayland-server-core.h>

namespace umbriel {

  struct CaptureApprovals::Client {
    CaptureApprovals& owner;
    wl_client* client;
    wl_listener destroy{};
    std::unordered_map<std::string, uint64_t> scopes;

    Client(CaptureApprovals& owner, wl_client* client) : owner(owner), client(client) {
      destroy.notify = [](wl_listener* listener, void*) {
        Client* self;
        self = wl_container_of(listener, self, destroy);
        for (const auto& [scope, peer] : self->scopes) {
          self->owner.m_store.expirePeer(peer);
        }
        self->owner.m_clients.erase(self->client);
      };
      wl_client_add_destroy_listener(client, &destroy);
    }
    ~Client() { wl_list_remove(&destroy.link); }

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
  };

  CaptureApprovals::CaptureApprovals() = default;
  CaptureApprovals::~CaptureApprovals() = default;

  void CaptureApprovals::stop() { m_clients.clear(); }

  void CaptureApprovals::ask(uint64_t session, const CaptureRequest& request) {
    m_hooks.ask(
        session,
        request.application.empty() ? std::string_view("unidentified application")
                                    : std::string_view(request.application),
        request.persistMode
    );
  }

  void CaptureApprovals::withdraw(uint64_t session) { m_hooks.withdraw(session); }

  uint64_t CaptureApprovals::peer(wl_client* client, const std::string& scope, bool create) {
    auto found = m_clients.find(client);
    if (!create) {
      if (found == m_clients.end()) {
        return 0;
      }
      const auto entry = found->second->scopes.find(scope);
      return entry != found->second->scopes.end() ? entry->second : 0;
    }
    if (found == m_clients.end()) {
      found = m_clients.emplace(client, std::make_unique<Client>(*this, client)).first;
    }
    uint64_t& id = found->second->scopes[scope];
    if (id == 0) {
      id = ++m_lastPeer;
    }
    return id;
  }

  void CaptureApprovals::forgetScope(wl_client* client, const std::string& scope) {
    if (const auto found = m_clients.find(client); found != m_clients.end()) {
      found->second->scopes.erase(scope);
    }
  }

  uint64_t CaptureApprovals::expireScope(wl_client* client, const std::string& scope) {
    const uint64_t expired = peer(client, scope, false);
    if (expired != 0) {
      m_store.expirePeer(expired);
      forgetScope(client, scope);
    }
    return expired;
  }

  std::optional<CaptureApprovals::Approval>
  CaptureApprovals::restore(const CaptureRequest& request, std::string_view token) {
    const uint64_t scoped = peer(request.client, request.applicationInstance, false);
    const bool newScope = request.persistMode == 1 && scoped == 0;
    const uint64_t holder = request.persistMode == 1 ? peer(request.client, request.applicationInstance)
        : request.persistMode == 0 && scoped != 0    ? scoped
                                                     : peer(request.client);
    if (auto grant = m_store.restore(token, request.application, request.capabilities, request.persistMode, holder)) {
      return Approval{.grant = *std::move(grant), .peer = holder};
    }
    if (newScope) {
      forgetScope(request.client, request.applicationInstance);
    }
    return std::nullopt;
  }

  std::optional<CaptureApprovals::Approval> CaptureApprovals::remember(const CaptureRequest& request) {
    const bool scoped = request.persistMode == 1;
    const bool newScope = scoped && peer(request.client, request.applicationInstance, false) == 0;
    const uint64_t holder = scoped ? peer(request.client, request.applicationInstance) : peer(request.client);
    if (auto grant = m_store.issue(request.application, request.capabilities, request.persistMode, holder)) {
      return Approval{.grant = *std::move(grant), .peer = holder};
    }
    if (newScope) {
      forgetScope(request.client, request.applicationInstance);
    }
    return std::nullopt;
  }

} // namespace umbriel
