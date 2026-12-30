#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

struct wl_client;
struct wl_display;
struct wl_global;
struct wl_listener;
struct wl_resource;
struct wlr_surface;

namespace umbriel::shellMaterial {
  struct MaterialObject;
  class Surface;

  // Serves umbriel_shell_material_v1 and owns the material of every wl_surface that ever asked for one. Requests are
  // parsed here; one outside the protocol's ranges changes nothing.
  class Protocol {
  public:
    // Throws std::runtime_error when the global cannot be created.
    explicit Protocol(wl_display* display);
    // Every client must be gone: a bound manager still refers to this object.
    ~Protocol();

    Protocol(const Protocol&) = delete;
    Protocol& operator=(const Protocol&) = delete;

    Surface* find(wlr_surface* surface) const;

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void getMaterial(wl_client* client, wl_resource* manager, uint32_t id, wl_resource* target);
    static void onSurfaceDestroy(wl_listener* listener, void* data);

    // Null after telling the client that memory ran out.
    MaterialObject* ensure(wl_client* client, wlr_surface* surface);

    wl_global* m_global = nullptr;
    uint64_t m_lastId = 0;
    std::unordered_map<wlr_surface*, std::unique_ptr<MaterialObject>> m_objects;
  };

} // namespace umbriel::shellMaterial
