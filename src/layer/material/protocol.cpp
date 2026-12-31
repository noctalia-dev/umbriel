#include "layer/material/protocol.h"

#include "layer/material/surface.h"
#include "umbriel-shell-material-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <new>
#include <optional>
#include <stdexcept>

namespace umbriel::shellMaterial {

  // A surface's material and the protocol object that sets it. The material outlives the object, until the surface
  // dies.
  struct MaterialObject {
    MaterialObject(Protocol& owner, uint64_t id, wlr_surface* target, wl_notify_func_t onSurfaceDestroy)
        : protocol(owner), surface(id, target) {
      surfaceDestroy.notify = onSurfaceDestroy;
      wl_signal_add(&target->events.destroy, &surfaceDestroy);
    }
    ~MaterialObject() {
      if (resource != nullptr) {
        wl_resource_set_user_data(resource, nullptr);
      }
      wl_list_remove(&surfaceDestroy.link);
    }

    MaterialObject(const MaterialObject&) = delete;
    MaterialObject& operator=(const MaterialObject&) = delete;

    Protocol& protocol;
    Surface surface;
    wl_resource* resource = nullptr;
    wl_listener surfaceDestroy{};
  };

  namespace {
    struct WireBox {
      wl_fixed_t x, y, width, height;
    };

    struct WireStyle {
      uint32_t tint, border;
      wl_fixed_t borderWidth, shadowAlpha;
      uint32_t blur;
    };

    constexpr wl_fixed_t kOne = 256;

    float logical(wl_fixed_t n) { return static_cast<float>(wl_fixed_to_double(n)); }

    void setColor(float* dest, uint32_t rgba) {
      for (int i = 0; i < 4; ++i) {
        dest[i] = static_cast<float>((rgba >> (24 - i * 8)) & 255) / 255.0F;
      }
    }

    void setBox(Material& m, const WireBox& box) {
      m.x = logical(box.x);
      m.y = logical(box.y);
      m.width = logical(box.width);
      m.height = logical(box.height);
    }

    // TL, TR, BR, BL.
    void setCorners(Material& m, const std::array<wl_fixed_t, 4>& radii) {
      std::ranges::transform(radii, m.corners, logical);
    }

    std::optional<Request> parseStyle(Role role, const WireStyle& style) {
      if (style.borderWidth < 0 || style.shadowAlpha < 0 || style.shadowAlpha > kOne || style.blur > 1) {
        return std::nullopt;
      }
      Request request{.role = role};
      auto& m = request.material;
      setColor(m.tint, style.tint);
      setColor(m.border, style.border);
      m.border_width = logical(style.borderWidth);
      m.shadow_alpha = logical(style.shadowAlpha);
      m.blur = style.blur != 0;
      return request;
    }

    std::optional<Request> parseBody(Role role, int32_t edge, const WireBox& box, const WireStyle& style) {
      if (edge < UMBRIEL_SHELL_MATERIAL_V1_EDGE_TOP
          || edge > UMBRIEL_SHELL_MATERIAL_V1_EDGE_RIGHT
          || box.width <= 0
          || box.height <= 0) {
        return std::nullopt;
      }
      auto request = parseStyle(role, style);
      if (request) {
        request->material.edge = edge;
        setBox(request->material, box);
      }
      return request;
    }

    MaterialObject* objectFrom(wl_resource* resource) {
      return static_cast<MaterialObject*>(wl_resource_get_user_data(resource));
    }

    // The surface may be gone while its material object still sends requests.
    void submit(wl_resource* resource, const Request& request) {
      if (auto* object = objectFrom(resource)) {
        object->surface.setPending(request);
      }
    }

    void setFrame(
        wl_client*, wl_resource* resource, wl_fixed_t thickness, wl_fixed_t radius, uint32_t tint, uint32_t border,
        wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      auto request = parseStyle(Role::Frame, {tint, border, borderWidth, shadowAlpha, blur});
      if (!request || thickness <= 0 || thickness > 32 * kOne || radius < 0) {
        return;
      }
      request->corners = Corners::Automatic;
      request->material.frame = logical(thickness);
      request->material.radius = logical(radius);
      submit(resource, *request);
    }

    void setBarBody(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t tl, wl_fixed_t tr, wl_fixed_t br, wl_fixed_t bl, uint32_t concave, uint32_t tint,
        uint32_t border, wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      auto request = parseBody(Role::Bar, edge, {x, y, width, height}, {tint, border, borderWidth, shadowAlpha, blur});
      if (!request || concave > 1 || std::min({tl, tr, br, bl}) < 0) {
        return;
      }
      request->corners = concave != 0 ? Corners::Automatic : Corners::Convex;
      setCorners(request->material, {tl, tr, br, bl});
      submit(resource, *request);
    }

    void setBar(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t tl, wl_fixed_t tr, wl_fixed_t br, wl_fixed_t bl, wl_fixed_t frame, uint32_t tint,
        uint32_t border, wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      auto request = parseBody(Role::Bar, edge, {x, y, width, height}, {tint, border, borderWidth, shadowAlpha, blur});
      if (!request || frame < 0) {
        return;
      }
      setCorners(request->material, {tl, tr, br, bl});
      request->material.frame = logical(frame);
      submit(resource, *request);
    }

    void setDetached(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t radius, uint32_t tint, uint32_t border, wl_fixed_t borderWidth,
        wl_fixed_t shadowAlpha, uint32_t blur, wl_fixed_t opacity
    ) {
      auto request =
          parseBody(Role::Detached, edge, {x, y, width, height}, {tint, border, borderWidth, shadowAlpha, blur});
      if (!request || radius < 0 || opacity < 0 || opacity > kOne) {
        return;
      }
      request->opacity = logical(opacity);
      request->material.detached = true;
      request->material.radius = logical(radius);
      submit(resource, *request);
    }

    // The bar a panel of this extent can join. A panel and its host may be set up in the same batch of requests, so the
    // host's pending state decides.
    Surface* panelHost(const MaterialObject& panel, wlr_surface* bar, const WireBox& box, wl_fixed_t depth) {
      auto* host = bar != nullptr && bar != panel.surface.surface() ? panel.protocol.find(bar) : nullptr;
      if (host == nullptr || host->pending().role != Role::Bar || host->current().role == Role::Panel) {
        return nullptr;
      }
      return depth <= (host->pending().material.edge < 2 ? box.height : box.width) ? host : nullptr;
    }

    void setPanel(
        wl_client* client, wl_resource* resource, wl_resource* bar, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t radius, wl_fixed_t depth
    ) {
      auto* object = objectFrom(resource);
      if (object == nullptr
          || wl_resource_get_client(bar) != client
          || width <= 0
          || height <= 0
          || radius < 0
          || depth < 0) {
        return;
      }
      const WireBox box{x, y, width, height};
      auto* host = panelHost(*object, wlr_surface_from_resource(bar), box, depth);
      if (host == nullptr) {
        return;
      }
      // Keep an independent backing if this host disappears or changes layers before the panel closes.
      Request request{.role = Role::Panel, .host = host->id(), .material = host->pending().material};
      setBox(request.material, box);
      request.material.radius = logical(radius);
      request.material.depth = logical(depth);
      request.material.frame = 0;
      object->surface.setPending(request);
    }

    void setPopupShadow(wl_client*, wl_resource* resource, wl_fixed_t radius, wl_fixed_t alpha) {
      if (radius < 0 || alpha < 0 || alpha > kOne) {
        return;
      }
      Request request{.role = Role::Popup};
      request.material.detached = true;
      request.material.radius = logical(radius);
      request.material.shadow_alpha = logical(alpha);
      submit(resource, request);
    }

    void setAlphaBlur(wl_client*, wl_resource* resource) { submit(resource, {.role = Role::AlphaBlur}); }

    void clear(wl_client*, wl_resource* resource) { submit(resource, {.role = Role::Cleared}); }

    void destroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void onResourceDestroy(wl_resource* resource) {
      if (auto* object = objectFrom(resource)) {
        object->resource = nullptr;
        object->surface.setPending({});
      }
    }

    constexpr struct umbriel_shell_material_v1_interface kMaterialImpl{
        .destroy = destroy,
        .set_bar = setBar,
        .set_panel = setPanel,
        .clear = clear,
        .set_detached = setDetached,
        .set_popup_shadow = setPopupShadow,
        .set_alpha_blur = setAlphaBlur,
        .set_frame = setFrame,
        .set_bar_body = setBarBody,
    };
  } // namespace

  Protocol::Protocol(wl_display* display)
      : m_global(wl_global_create(display, &umbriel_shell_material_manager_v1_interface, 3, this, bind)) {
    if (m_global == nullptr) {
      throw std::runtime_error("failed to create shell material manager");
    }
  }

  Protocol::~Protocol() { wl_global_destroy(m_global); }

  void Protocol::onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    MaterialObject* object;
    object = wl_container_of(listener, object, surfaceDestroy);
    object->protocol.m_objects.erase(object->surface.surface());
  }

  Surface* Protocol::find(wlr_surface* surface) const {
    const auto found = m_objects.find(surface);
    return found != m_objects.end() ? &found->second->surface : nullptr;
  }

  MaterialObject* Protocol::ensure(wl_client* client, wlr_surface* surface) {
    if (const auto found = m_objects.find(surface); found != m_objects.end()) {
      return found->second.get();
    }
    try {
      auto object = std::make_unique<MaterialObject>(*this, ++m_lastId, surface, onSurfaceDestroy);
      return m_objects.emplace(surface, std::move(object)).first->second.get();
    } catch (const std::bad_alloc&) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
  }

  void Protocol::getMaterial(wl_client* client, wl_resource* manager, uint32_t id, wl_resource* target) {
    auto* surface = wlr_surface_from_resource(target);
    if (surface == nullptr || wl_resource_get_client(target) != client) {
      wl_resource_post_error(manager, WL_DISPLAY_ERROR_INVALID_OBJECT, "invalid material surface");
      return;
    }
    auto* object = static_cast<Protocol*>(wl_resource_get_user_data(manager))->ensure(client, surface);
    if (object == nullptr) {
      return;
    }
    if (object->resource != nullptr) {
      wl_resource_post_error(manager, WL_DISPLAY_ERROR_INVALID_OBJECT, "surface already has a material");
      return;
    }
    object->resource =
        wl_resource_create(client, &umbriel_shell_material_v1_interface, wl_resource_get_version(manager), id);
    if (object->resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(object->resource, &kMaterialImpl, object, onResourceDestroy);
  }

  void Protocol::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_shell_material_manager_v1_interface kImpl{
        .destroy = destroy, .get_material = getMaterial
    };
    auto* manager =
        wl_resource_create(client, &umbriel_shell_material_manager_v1_interface, static_cast<int>(version), id);
    if (manager == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(manager, &kImpl, data, nullptr);
  }

} // namespace umbriel::shellMaterial
