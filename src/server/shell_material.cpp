#include "server/shell_material.h"

#include "config/config.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "umbriel-shell-material-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>

namespace umbriel::shellMaterial {
  namespace {
    using Material = fx_shell_material;
    enum class Role { None, Bar, Panel, Detached, Popup, AlphaBlur };

    constexpr bool drawsMaterial(Role role) {
      return role == Role::Bar || role == Role::Panel || role == Role::Detached;
    }

    // Only values cross a cached commit. A destroyed host can never alias a new wl_surface at the same address.
    struct State {
      Role role{};
      uint64_t host{};
      uint64_t revision{};
      float opacity{1.0F};
      Material material{};
    };

    bool sameBase(const Material& a, const Material& b);
    struct Surface {
      wlr_surface_synced synced{};
      State pending{}, current{};
      uint64_t id{}, revision{}, applied{};
      float reserved{};
      wl_resource* resource{};
      wl_listener destroy{}, nodeDestroy{};
      wlr_scene_blur* node{};
      bool joined{};

      State& state(bool next = false) {
        auto* surface = synced.surface;
        return *static_cast<State*>(
            wlr_surface_synced_get_state(&synced, next ? &surface->pending : &surface->current)
        );
      }

      void set(State value) {
        auto& next = state(true);
        if (next.role == value.role
            && next.host == value.host
            && next.opacity == value.opacity
            && next.material.depth == value.material.depth
            && sameBase(next.material, value.material)) {
          return;
        }
        value.revision = ++revision;
        next = value;
      }

      void hide() {
        if (node) {
          wlr_scene_node_destroy(&node->node);
        }
      }
    };

    void nodeDestroyed(wl_listener* listener, void*) {
      Surface* surface;
      surface = wl_container_of(listener, surface, nodeDestroy);
      wl_list_remove(&listener->link);
      surface->node = nullptr;
    }

    void surfaceDestroyed(wl_listener* listener, void*) {
      Surface* surface;
      surface = wl_container_of(listener, surface, destroy);
      if (surface->resource) {
        wl_resource_set_user_data(surface->resource, nullptr);
      }
      surface->hide();
      wl_list_remove(&listener->link);
      wlr_surface_synced_finish(&surface->synced);
      delete surface;
    }

    Surface* lookup(wlr_surface* surface) {
      auto* listener = wl_signal_get(&surface->events.destroy, surfaceDestroyed);
      Surface* result = nullptr;
      return listener ? wl_container_of(listener, result, destroy) : nullptr;
    }

    Surface* ensure(wl_client* client, wlr_surface* surface) {
      if (auto* existing = lookup(surface)) {
        return existing;
      }
      static constexpr wlr_surface_synced_impl impl{
          .state_size = sizeof(State),
          .init_state = nullptr,
          .finish_state = nullptr,
          .move_state = nullptr,
          .commit = nullptr,
      };
      auto* item = new (std::nothrow) Surface;
      if (!item || !wlr_surface_synced_init(&item->synced, surface, &impl, &item->pending, &item->current)) {
        delete item;
        wl_client_post_no_memory(client);
        return nullptr;
      }
      static uint64_t nextId = 0;
      item->id = ++nextId;
      item->destroy.notify = surfaceDestroyed;
      wl_signal_add(&surface->events.destroy, &item->destroy);
      return item;
    }

    float logical(wl_fixed_t n) { return static_cast<float>(wl_fixed_to_double(n)); }

    void color(float* dest, uint32_t rgba) {
      for (int i = 0; i < 4; ++i) {
        dest[i] = static_cast<float>((rgba >> (24 - i * 8)) & 255) / 255.0F;
      }
    }

    Surface* owner(wl_resource* resource) { return static_cast<Surface*>(wl_resource_get_user_data(resource)); }

    void setBody(
        wl_resource* resource, Material m, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, uint32_t tint, uint32_t border, wl_fixed_t borderWidth, wl_fixed_t shadowAlpha,
        uint32_t blur, float opacity = 1.0F
    ) {
      m.edge = edge;
      m.x = logical(x);
      m.y = logical(y);
      m.width = logical(width);
      m.height = logical(height);
      m.border_width = logical(borderWidth);
      m.shadow_alpha = logical(shadowAlpha);
      auto* item = owner(resource);
      if (!item
          || m.edge < 0
          || m.edge > 3
          || m.width <= 0
          || m.height <= 0
          || m.radius < 0
          || m.frame < 0
          || m.border_width < 0
          || m.shadow_alpha < 0
          || m.shadow_alpha > 1
          || opacity < 0
          || opacity > 1
          || blur > 1) {
        return;
      }
      color(m.tint, tint);
      color(m.border, border);
      m.blur = blur;
      item->set({.role = m.detached ? Role::Detached : Role::Bar, .opacity = opacity, .material = m});
    }

    void setBar(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t tl, wl_fixed_t tr, wl_fixed_t br, wl_fixed_t bl, wl_fixed_t frame, uint32_t tint,
        uint32_t border, wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      Material m{};
      m.corners[0] = logical(tl);
      m.corners[1] = logical(tr);
      m.corners[2] = logical(br);
      m.corners[3] = logical(bl);
      m.frame = logical(frame);
      setBody(resource, m, edge, x, y, width, height, tint, border, borderWidth, shadowAlpha, blur);
    }

    void setDetached(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t radius, uint32_t tint, uint32_t border, wl_fixed_t borderWidth,
        wl_fixed_t shadowAlpha, uint32_t blur, wl_fixed_t opacity
    ) {
      Material m{};
      m.radius = logical(radius);
      m.detached = true;
      setBody(resource, m, edge, x, y, width, height, tint, border, borderWidth, shadowAlpha, blur, logical(opacity));
    }

    void setPanel(
        wl_client* client, wl_resource* resource, wl_resource* bar, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t radius, wl_fixed_t depth
    ) {
      auto* item = owner(resource);
      auto* hostSurface = wlr_surface_from_resource(bar);
      if (!item
          || !hostSurface
          || wl_resource_get_client(bar) != client
          || item->synced.surface == hostSurface
          || width <= 0
          || height <= 0
          || radius < 0
          || depth < 0
          || depth > std::max(width, height)) {
        return;
      }
      auto* host = lookup(hostSurface);
      if (!host
          || host->state(true).role != Role::Bar
          || host->state().role == Role::Panel
          || depth > (host->state(true).material.edge < 2 ? height : width)) {
        return;
      }
      // Keep an independent backing if this host disappears or changes layers before the panel closes.
      Material m = host->state(true).material;
      m.x = logical(x);
      m.y = logical(y);
      m.width = logical(width);
      m.height = logical(height);
      m.radius = logical(radius);
      m.depth = logical(depth);
      m.frame = 0;
      item->set({.role = Role::Panel, .host = host->id, .material = m});
    }

    void setPopupShadow(wl_client*, wl_resource* resource, wl_fixed_t radius, wl_fixed_t alpha) {
      auto* item = owner(resource);
      if (!item || radius < 0 || alpha < 0 || alpha > wl_fixed_from_int(1)) {
        return;
      }
      Material m{};
      m.detached = true;
      m.radius = logical(radius);
      m.shadow_alpha = logical(alpha);
      item->set({.role = Role::Popup, .material = m});
    }

    void setAlphaBlur(wl_client*, wl_resource* resource) {
      if (auto* item = owner(resource)) {
        item->set({.role = Role::AlphaBlur});
      }
    }

    void clear(wl_client*, wl_resource* resource) {
      if (auto* item = owner(resource)) {
        item->set({});
      }
    }

    void destroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void release(wl_resource* resource) {
      if (auto* item = owner(resource)) {
        item->resource = nullptr;
        item->set({});
      }
    }

    void getMaterial(wl_client* client, wl_resource* manager, uint32_t id, wl_resource* target) {
      static constexpr struct umbriel_shell_material_v1_interface impl{
          .destroy = destroy,
          .set_bar = setBar,
          .set_panel = setPanel,
          .clear = clear,
          .set_detached = setDetached,
          .set_popup_shadow = setPopupShadow,
          .set_alpha_blur = setAlphaBlur,
      };
      auto* surface = wlr_surface_from_resource(target);
      if (!surface || wl_resource_get_client(target) != client) {
        wl_resource_post_error(manager, WL_DISPLAY_ERROR_INVALID_OBJECT, "invalid material surface");
        return;
      }
      auto* item = ensure(client, surface);
      if (!item) {
        return;
      }
      if (item->resource) {
        wl_resource_post_error(manager, WL_DISPLAY_ERROR_INVALID_OBJECT, "surface already has a material");
        return;
      }
      item->resource =
          wl_resource_create(client, &umbriel_shell_material_v1_interface, wl_resource_get_version(manager), id);
      if (!item->resource) {
        wl_client_post_no_memory(client);
        return;
      }
      wl_resource_set_implementation(item->resource, &impl, item, release);
    }

    void bind(wl_client* client, void*, uint32_t version, uint32_t id) {
      static constexpr struct umbriel_shell_material_manager_v1_interface impl{
          .destroy = destroy, .get_material = getMaterial
      };
      auto* manager =
          wl_resource_create(client, &umbriel_shell_material_manager_v1_interface, static_cast<int>(version), id);
      if (!manager) {
        wl_client_post_no_memory(client);
        return;
      }
      wl_resource_set_implementation(manager, &impl, nullptr, nullptr);
    }

    LayerSurface* layerFor(wlr_scene_node* node) {
      auto* tag = sceneNodeFrom(node->data);
      return tag && tag->kind == SceneNodeKind::LayerSurface ? static_cast<LayerSurface*>(tag) : nullptr;
    }

    Surface* member(LayerSurface* layer) {
      return layer && layer->scene() ? lookup(layer->layerSurface()->surface) : nullptr;
    }

    constexpr uint32_t layers[] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND
    };

    Surface* frameOwner(Output& output) {
      Surface* owner = nullptr;
      float thickness = 0;
      for (auto layer : layers) {
        wlr_scene_node* node;
        wl_list_for_each_reverse(node, &output.layerTree(layer)->children, link) {
          auto* ls = layerFor(node);
          auto* item = member(ls);
          if (!item || !ls->mapped() || !node->enabled) {
            continue;
          }
          // Promotion to overlay must not transfer an equal frame between bars.
          const float candidate = item->state().material.frame;
          if (candidate > thickness || (owner && candidate == thickness && item->id < owner->id)) {
            thickness = candidate;
            owner = item;
          }
        }
      }
      return owner;
    }

    // Keep the committed multiplier intact so a reload can restyle idle surfaces.
    void resolveShadow(Material& m) {
      const auto& cfg = config();
      const auto& style = cfg.appearance.shadow;
      const auto& rgba = cfg.colors.shadow;
      m.shadow_alpha = style.enabled ? m.shadow_alpha * rgba[3] : 0.0F;
      if (m.shadow_alpha > 0) {
        std::copy_n(rgba.begin(), 3, m.shadow_color);
        m.shadow_softness = static_cast<float>(style.softness);
        m.shadow_x = static_cast<float>(style.offsetX);
        m.shadow_y = static_cast<float>(style.offsetY);
      }
    }

    float padding(const Material& m, float offset) { return 1.0F + m.shadow_softness + std::abs(offset); }

    Material placed(Surface& surface, wlr_scene_node& node, Surface* frame) {
      auto m = surface.state().material;
      resolveShadow(m);
      if (m.detached) {
        m.reveal = m.edge < 2 ? m.height + padding(m, m.shadow_y) : m.width + padding(m, m.shadow_x);
      }
      m.x += static_cast<float>(node.x);
      m.y += static_cast<float>(node.y);
      if (&surface != frame) {
        m.frame = 0;
      }
      return m;
    }

    bool join(Material& bar, const Material& panel) {
      const bool horizontal = bar.edge < 2;
      const bool reverse = bar.edge % 2 != 0;
      const float extent = horizontal ? panel.height : panel.width;
      const float start = horizontal ? panel.x : panel.y;
      const float end = start + (horizontal ? panel.width : panel.height);
      const float origin = horizontal ? bar.x : bar.y;
      const float contact = (horizontal ? bar.y : bar.x) + (reverse ? 0 : (horizontal ? bar.height : bar.width));
      const float near = (horizontal ? panel.y : panel.x) + (reverse ? extent : 0);
      if (panel.depth > extent
          || std::abs(contact - near) > 1
          || end <= origin
          || start >= origin + (horizontal ? bar.width : bar.height)) {
        return false;
      }
      if (panel.depth > 0) {
        bar.panel_start = start;
        bar.panel_end = end;
        bar.panel_radius = panel.radius;
        bar.depth = std::max(0.0F, panel.depth + (reverse ? contact - near : near - contact));
      }
      return true;
    }

    struct Region {
      pixman_region32_t pixels;
      int width, height;
      Region(int w, int h) : width(w), height(h) { pixman_region32_init(&pixels); }
      ~Region() { pixman_region32_fini(&pixels); }

      void add(float left, float top, float right, float bottom) {
        left = std::max(0.0F, left);
        top = std::max(0.0F, top);
        right = std::min(static_cast<float>(width), right);
        bottom = std::min(static_cast<float>(height), bottom);
        if (left >= right || top >= bottom) {
          return;
        }
        const int x = static_cast<int>(std::floor(left));
        const int y = static_cast<int>(std::floor(top));
        const int w = static_cast<int>(std::ceil(right)) - x;
        const int h = static_cast<int>(std::ceil(bottom)) - y;
        pixman_region32_union_rect(&pixels, &pixels, x, y, w, h);
      }

      void include(const Material& m, bool panelOnly = false) {
        const float dx = padding(m, m.shadow_x);
        const float dy = padding(m, m.shadow_y);
        if (!panelOnly) {
          const float limit = 0.5F * std::min(m.width, m.height);
          const float flare = m.detached ? 0.0F : std::clamp(-*std::ranges::min_element(m.corners), 0.0F, limit);
          float l = m.x - dx - flare, t = m.y - dy - flare;
          float r = m.x + m.width + dx + flare, b = m.y + m.height + dy + flare;
          if (m.detached) {
            switch (m.edge) {
            case 0:
              b = std::min(b, m.y + m.reveal + 1);
              break;
            case 1:
              t = std::max(t, m.y + m.height - m.reveal - 1);
              break;
            case 2:
              r = std::min(r, m.x + m.reveal + 1);
              break;
            case 3:
              l = std::max(l, m.x + m.width - m.reveal - 1);
              break;
            }
          }
          add(l, t, r, b);
          if (m.frame > 0) {
            const auto w = static_cast<float>(width), h = static_cast<float>(height);
            add(0, 0, w, m.frame + dy);
            add(0, h - m.frame - dy, w, h);
            add(0, 0, m.frame + dx, h);
            add(w - m.frame - dx, 0, w, h);
            const float radius = std::min(limit, std::max(flare, *std::ranges::max_element(m.corners)));
            if (radius > 0) {
              // Rounded corners of the inner hole, including the two displaced by a flush bar.
              const float rw = m.frame + dx + radius, rh = m.frame + dy + radius;
              const float left = m.edge == 2 ? std::max(rw, m.x + m.width + dx + radius) : rw;
              const float right = m.edge == 3 ? std::min(w - rw, m.x - dx - radius) : w - rw;
              const float top = m.edge == 0 ? std::max(rh, m.y + m.height + dy + radius) : rh;
              const float bottom = m.edge == 1 ? std::min(h - rh, m.y - dy - radius) : h - rh;
              add(0, 0, left, top);
              add(right, 0, w, top);
              add(0, bottom, left, h);
              add(right, bottom, w, h);
            }
          }
        }
        if (m.depth > 0) {
          const float x = m.edge == 3 ? m.x - m.depth : m.x + m.width;
          const float y = m.edge == 1 ? m.y - m.depth : m.y + m.height;
          const float a = m.panel_start - m.panel_radius, b = m.panel_end + m.panel_radius;
          const float pad = std::min(m.border_width + m.panel_radius, m.edge < 2 ? m.height : m.width);
          if (m.edge < 2) {
            add(a - dx, y - dy - pad, b + dx, y + m.depth + dy + pad);
          } else {
            add(x - dx - pad, a - dy, x + m.depth + dx + pad, b + dy);
          }
        }
      }

      void damage(Output& output) {
        const float scale = output.wlr()->scale;
        int count;
        const auto* boxes = pixman_region32_rectangles(&pixels, &count);
        for (int i = 0; i < count; ++i) {
          const auto& box = boxes[i];
          const int x = static_cast<int>(std::floor(box.x1 * scale));
          const int y = static_cast<int>(std::floor(box.y1 * scale));
          const wlr_box damage{
              x, y, static_cast<int>(std::ceil(box.x2 * scale)) - x, static_cast<int>(std::ceil(box.y2 * scale)) - y
          };
          wlr_scene_output_damage_box(output.sceneOutput(), &damage);
        }
      }
    };

    bool sameBase(const Material& a, const Material& b) {
      return a.edge == b.edge
          && a.x == b.x
          && a.y == b.y
          && a.width == b.width
          && a.height == b.height
          && a.frame == b.frame
          && a.radius == b.radius
          && std::ranges::equal(a.corners, b.corners)
          && std::ranges::equal(a.tint, b.tint)
          && std::ranges::equal(a.border, b.border)
          && a.border_width == b.border_width
          && a.shadow_alpha == b.shadow_alpha
          && a.shadow_softness == b.shadow_softness
          && std::ranges::equal(a.shadow_color, b.shadow_color)
          && a.shadow_x == b.shadow_x
          && a.shadow_y == b.shadow_y
          && a.blur == b.blur
          && a.detached == b.detached
          && a.reveal == b.reveal;
    }

    bool ensureNode(Surface& item, wlr_scene_tree* tree) {
      auto*& node = item.node;
      if (!node) {
        // Publish only after the material, clip and size agree.
        node = wlr_scene_blur_create(tree, 0, 0);
        if (!node) {
          wl_client_post_no_memory(wl_resource_get_client(item.synced.surface->resource));
          return false;
        }
        wlr_scene_node_set_enabled(&node->node, false);
        item.nodeDestroy.notify = nodeDestroyed;
        wl_signal_add(&node->node.events.destroy, &item.nodeDestroy);
        wlr_scene_node_lower_to_bottom(&node->node);
      }
      return true;
    }

    void show(Output& output, wlr_scene_tree* tree, Surface& item, Material m, int width, int height) {
      const auto& blur = config().appearance.blur;
      m.blur = m.blur && blur.enabled && blur.clientRequests && m.tint[3] < 1;
      m.frame = std::min(m.frame, 0.5F * static_cast<float>(std::min(width, height)));
      if (!ensureNode(item, tree)) {
        return;
      }
      auto* node = item.node;
      wlr_scene_blur_set_alpha(node, item.state().opacity);
      wlr_scene_node_set_position(&node->node, -tree->node.x, -tree->node.y);
      const auto& old = node->shell;
      const bool panelOnly = node->has_shell_material && sameBase(old, m);
      if (panelOnly
          && node->width == width
          && node->height == height
          && old.panel_start == m.panel_start
          && old.panel_end == m.panel_end
          && old.depth == m.depth
          && old.panel_radius == m.panel_radius) {
        return;
      }
      Region clip(width, height);
      clip.include(m);
      if (node->has_shell_material) {
        Region damage(width, height);
        damage.include(old, panelOnly);
        damage.include(m, panelOnly);
        damage.damage(output);
      }
      wlr_scene_blur_set_shell_material(node, &m);
      if (!wlr_scene_node_set_clip_region(&node->node, &clip.pixels)) {
        item.hide();
        wl_client_post_no_memory(wl_resource_get_client(item.synced.surface->resource));
        return;
      }
      wlr_scene_blur_set_size(node, width, height);
      wlr_scene_node_set_enabled(&node->node, true);
    }

    bool unobstructed(
        wlr_scene_node* lower, wlr_scene_node* upper, const Material& moved, int width, int height, bool panelOnly
    ) {
      if (lower->link.next == &upper->link) {
        return true;
      }
      Region bounds(width, height);
      bounds.include(moved, panelOnly);
      for (auto* link = lower->link.next; link != &upper->link; link = link->next) {
        wlr_scene_node* node;
        node = wl_container_of(link, node, link);
        if (!node->enabled) {
          continue;
        }
        auto* layer = layerFor(node);
        if (!layer) {
          return false;
        }
        if (!layer->mapped()) {
          continue;
        }
        Region occupied(width, height);
        wlr_box extents{};
        wlr_surface_get_extents(layer->layerSurface()->surface, &extents);
        const float x = static_cast<float>(node->x) + extents.x;
        const float y = static_cast<float>(node->y) + extents.y;
        occupied.add(x, y, x + extents.width, y + extents.height);
        if (auto* blocker = member(layer); blocker && drawsMaterial(blocker->state().role)) {
          occupied.include(placed(*blocker, *node, blocker));
        }
        pixman_region32_intersect(&occupied.pixels, &occupied.pixels, &bounds.pixels);
        if (pixman_region32_not_empty(&occupied.pixels)) {
          return false;
        }
      }
      return true;
    }

    // Only move the upper member's backing. Both content trees keep their original stacking and input order.
    bool attach(
        wlr_scene_node* lower, LayerSurface& layer, Surface& item, Surface* frame, Material& material, int width,
        int height
    ) {
      for (auto* link = lower->link.next; link != &lower->parent->children; link = link->next) {
        wlr_scene_node* upper;
        upper = wl_container_of(link, upper, link);
        auto* other = layerFor(upper);
        auto* candidate = member(other);
        if (!candidate
            || !upper->enabled
            || !other->mapped()
            || candidate->joined
            || other->captureBlocked() != layer.captureBlocked()) {
          continue;
        }
        const bool barFirst = item.state().role == Role::Bar;
        auto& bar = barFirst ? item : *candidate;
        auto& panel = barFirst ? *candidate : item;
        if (bar.state().role != Role::Bar || panel.state().role != Role::Panel || panel.state().host != bar.id) {
          continue;
        }
        const auto moved = placed(*candidate, *upper, frame);
        auto combined = barFirst ? material : moved;
        if (join(combined, barFirst ? moved : material)
            && unobstructed(lower, upper, barFirst ? combined : moved, width, height, barFirst)) {
          material = combined;
          candidate->joined = true;
          return true;
        }
      }
      return false;
    }
  } // namespace

  bool init(wl_display* display) {
    return wl_global_create(display, &umbriel_shell_material_manager_v1_interface, 2, nullptr, bind) != nullptr;
  }

  bool active(wlr_surface* surface) {
    auto* item = lookup(surface);
    return item && drawsMaterial(item->state().role);
  }

  bool alphaBlur(wlr_surface* surface) {
    auto* item = lookup(surface);
    return item && item->state().role == Role::AlphaBlur;
  }

  void updatePopup(wlr_surface* surface, wlr_scene_tree* tree, const wlr_box& geometry) {
    auto* item = lookup(surface);
    if (!item) {
      return;
    }
    const auto& state = item->state();
    auto m = state.material;
    resolveShadow(m);
    // The popup tree is rooted at the xdg window geometry, not the wl_surface origin.
    const int padX = static_cast<int>(std::ceil(padding(m, m.shadow_x)));
    const int padY = static_cast<int>(std::ceil(padding(m, m.shadow_y)));
    if (!tree
        || !surface->mapped
        || state.role != Role::Popup
        || m.shadow_alpha <= 0
        || geometry.width <= 0
        || geometry.height <= 0
        || geometry.width > std::numeric_limits<int>::max() - 2 * padX
        || geometry.height > std::numeric_limits<int>::max() - 2 * padY) {
      item->hide();
      return;
    }
    if (!ensureNode(*item, tree)) {
      return;
    }
    auto* node = item->node;
    m.x = static_cast<float>(padX);
    m.y = static_cast<float>(padY);
    m.width = static_cast<float>(geometry.width);
    m.height = static_cast<float>(geometry.height);
    m.reveal = m.height + m.y;
    wlr_scene_blur_set_alpha(node, 1.0F);
    if (!node->has_shell_material || !sameBase(node->shell, m)) {
      wlr_scene_node_set_enabled(&node->node, false);
      wlr_scene_blur_set_shell_material(node, &m);
      wlr_scene_node_set_position(&node->node, -padX, -padY);
      wlr_scene_blur_set_size(node, geometry.width + 2 * padX, geometry.height + 2 * padY);
      wlr_scene_node_set_enabled(&node->node, true);
    }
  }

  void committed(LayerSurface& layer) {
    auto* item = member(&layer);
    if (!item || item->applied == item->state().revision) {
      return;
    }
    const auto& state = item->state();
    const bool arrange = item->reserved != state.material.frame;
    item->reserved = state.material.frame;
    item->applied = state.revision;
    if (auto* output = layer.output()) {
      output->markDirty(arrange ? Dirty::LayerArrange : Dirty::ShellMaterial);
    }
  }

  void reserve(Output& output, const wlr_box& area, wlr_box& usable) {
    if (auto* frame = frameOwner(output)) {
      const int inset =
          std::min(static_cast<int>(std::ceil(frame->state().material.frame)), std::min(area.width, area.height) / 2);
      const int right = std::min(usable.x + usable.width, area.width - inset);
      const int bottom = std::min(usable.y + usable.height, area.height - inset);
      usable.x = std::max(usable.x, inset);
      usable.y = std::max(usable.y, inset);
      usable.width = std::max(0, right - usable.x);
      usable.height = std::max(0, bottom - usable.y);
    }
  }

  void update(Output& output) {
    int width, height;
    wlr_output_transformed_resolution(output.wlr(), &width, &height);
    if (width <= 0 || height <= 0) {
      return;
    }
    width = static_cast<int>(std::ceil(static_cast<double>(width) / output.wlr()->scale));
    height = static_cast<int>(std::ceil(static_cast<double>(height) / output.wlr()->scale));
    auto* frame = frameOwner(output);
    for (auto level : layers) {
      wlr_scene_node* node;
      wl_list_for_each(node, &output.layerTree(level)->children, link) {
        auto* layer = layerFor(node);
        auto* item = member(layer);
        if (!item) {
          continue;
        }
        const auto role = item->state().role;
        if (item->joined
            || !layer->mapped()
            || !node->enabled
            || !drawsMaterial(role)
            || node->x == std::numeric_limits<int>::min()
            || node->y == std::numeric_limits<int>::min()) {
          item->joined = false;
          item->hide();
          continue;
        }
        auto m = placed(*item, *node, frame);
        if (role != Role::Detached && !attach(node, *layer, *item, frame, m, width, height) && role == Role::Panel) {
          if (m.depth <= 0) {
            item->hide();
            continue;
          }
          m.detached = true;
          m.reveal = m.depth;
          // A panel's depth excludes the shadow. Only clip while the body is still opening.
          const bool horizontal = m.edge < 2;
          if (m.depth >= (horizontal ? m.height : m.width)) {
            m.reveal += padding(m, horizontal ? m.shadow_y : m.shadow_x);
          }
          m.depth = 0;
        }
        show(output, layer->scene()->tree, *item, m, width, height);
      }
    }
  }
} // namespace umbriel::shellMaterial
