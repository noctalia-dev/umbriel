#pragma once

#include <functional>
#include <wayland-server-core.h>

struct wlr_security_context_v1_state;
struct wlr_security_context_manager_v1;

namespace umbriel {

  // Which protocol globals each client sees. Every decision about a client is made once and holds for its whole
  // connection, because the display asks both when it advertises a global and when the client binds it.
  class ClientPolicy {
  public:
    using AdmitsGlobal = std::function<bool(const wl_client*, const wl_global*)>;

    // Serves wp_security_context_v1 and filters the display from here on. `advertiseOutputManager` decides about
    // xdg-output for one client. Throws std::runtime_error when the protocol cannot be served.
    ClientPolicy(wl_display* display, AdmitsGlobal advertiseOutputManager);
    // The clients are gone by now, and the display is not.
    ~ClientPolicy();

    ClientPolicy(const ClientPolicy&) = delete;
    ClientPolicy& operator=(const ClientPolicy&) = delete;

    // The login screen serves the greeter and what it needs, nothing else.
    void restrictToGreeter();
    // The security-context metadata for a restricted client, or null for a client on the ordinary socket.
    const wlr_security_context_v1_state* securityContext(const wl_client* client) const;

  private:
    static bool filterGlobal(const wl_client* client, const wl_global* global, void* data);

    wl_display* m_display;
    wlr_security_context_manager_v1* m_securityContexts;
    AdmitsGlobal m_advertiseOutputManager;
    wl_listener m_clientCreated{};
  };

} // namespace umbriel
