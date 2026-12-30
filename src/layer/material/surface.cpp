#include "layer/material/surface.h"

#include <new>
#include <type_traits>

namespace umbriel::shellMaterial {

  bool Request::operator==(const Request& other) const {
    return role == other.role
        && corners == other.corners
        && host == other.host
        && opacity == other.opacity
        && material.depth == other.material.depth
        && sameBody(material, other.material);
  }

  Surface::Surface(uint64_t id, wlr_surface* surface) : m_id(id) {
    static_assert(std::is_trivially_copyable_v<State>);
    static constexpr wlr_surface_synced_impl kImpl{
        .state_size = sizeof(State),
        .init_state = nullptr,
        .finish_state = nullptr,
        .move_state = nullptr,
        .commit = nullptr,
    };
    if (!wlr_surface_synced_init(&m_synced, surface, &kImpl, &m_pending, &m_current)) {
      throw std::bad_alloc{};
    }
  }

  Surface::~Surface() { wlr_surface_synced_finish(&m_synced); }

  wl_client* Surface::client() const { return wl_resource_get_client(surface()->resource); }

  Surface::State& Surface::state(const wlr_surface_state& slot) {
    return *static_cast<State*>(wlr_surface_synced_get_state(&m_synced, &slot));
  }

  const Request& Surface::pending() { return state(surface()->pending).request; }

  const Request& Surface::current() { return state(surface()->current).request; }

  void Surface::setPending(const Request& request) {
    auto& next = state(surface()->pending);
    if (next.request != request) {
      next = {.request = request, .revision = ++m_revision};
    }
  }

  Dirty Surface::applyCommit() {
    const auto& committed = state(surface()->current);
    if (m_applied == committed.revision) {
      return Dirty::None;
    }
    m_applied = committed.revision;
    // The frame is reserved from the usable area.
    const float frame = committed.request.material.frame;
    const bool arrange = m_reserved != frame;
    m_reserved = frame;
    return arrange ? Dirty::LayerArrange : Dirty::ShellMaterial;
  }

} // namespace umbriel::shellMaterial
