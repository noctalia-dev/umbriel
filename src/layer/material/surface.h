#pragma once

#include "core/dirty.h"
#include "layer/material/backing.h"
#include "layer/material/material.h"

#include <cstdint>

namespace umbriel::shellMaterial {

  // Cleared is the client's own request for no backdrop. None is a surface it has said nothing about.
  enum class Role : uint8_t { None, Cleared, Bar, Frame, Panel, Detached, Popup, AlphaBlur };
  enum class Corners : uint8_t { Explicit, Convex, Automatic };

  constexpr bool drawsMaterial(Role role) {
    return role == Role::Bar || role == Role::Frame || role == Role::Panel || role == Role::Detached;
  }

  // One decoration request, parsed from the wire. Its values are within the ranges of the protocol.
  struct Request {
    Role role{};
    Corners corners{};
    uint64_t host{}; // Surface::id() of the bar a panel joins.
    float opacity{1.0F};
    Material material{};

    bool operator==(const Request& other) const;
  };

  // The material of one wl_surface: the request committed with it and the backing drawn from that request.
  class Surface {
  public:
    // Throws std::bad_alloc. `id` is never reused, so a destroyed host cannot alias a new surface at its address.
    Surface(uint64_t id, wlr_surface* surface);
    ~Surface();

    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    uint64_t id() const { return m_id; }
    wlr_surface* surface() const { return m_synced.surface; }
    wl_client* client() const;

    // What the next wl_surface.commit applies, and what the last one applied.
    const Request& pending();
    const Request& current();
    void setPending(const Request& request);

    // What the surface's output has to redo for the commit that just happened.
    Dirty applyCommit();

    Backing& backing() { return m_backing; }

  private:
    // Only values cross a cached commit, so wlroots may copy the state as bytes.
    struct State {
      Request request{};
      uint64_t revision{};
    };
    State& state(const wlr_surface_state& slot);

    wlr_surface_synced m_synced{};
    State m_pending{}, m_current{};
    uint64_t m_id;
    uint64_t m_revision = 0, m_applied = 0;
    float m_reserved = 0;
    Backing m_backing;
  };

} // namespace umbriel::shellMaterial
