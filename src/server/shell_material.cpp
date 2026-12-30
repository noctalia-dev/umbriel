#include "server/shell_material.h"

#include "config/config.h"
#include "layer/layer_surface.h"
#include "scene/desktop_output.h"
#include "server/shell_mask.h"
#include "umbriel-shell-material-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <ranges>

namespace umbriel::shellMaterial {
  namespace {
    using Material = fx_shell_material;
    enum class Role : uint8_t { None, Bar, Frame, Panel, Detached, Popup, AlphaBlur };
    enum class Corners : uint8_t { Explicit, Convex, Automatic };

    constexpr bool drawsMaterial(Role role) {
      return role == Role::Bar || role == Role::Frame || role == Role::Panel || role == Role::Detached;
    }

    // Only values cross a cached commit. A destroyed host can never alias a new wl_surface at the same address.
    struct State {
      Role role{};
      Corners corners{};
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
      std::unique_ptr<ShellMask> mask;

      State& state(bool next = false) {
        auto* surface = synced.surface;
        return *static_cast<State*>(
            wlr_surface_synced_get_state(&synced, next ? &surface->pending : &surface->current)
        );
      }

      void set(State value) {
        auto& next = state(true);
        if (next.role == value.role
            && next.corners == value.corners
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
      surface->mask.reset();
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
        uint32_t blur, float opacity = 1.0F, Corners corners = Corners::Explicit, Role role = Role::Bar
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
          || (role != Role::Frame && (m.width <= 0 || m.height <= 0))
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
      item->set({.role = m.detached ? Role::Detached : role, .corners = corners, .opacity = opacity, .material = m});
    }

    void setFrame(
        wl_client*, wl_resource* resource, wl_fixed_t thickness, wl_fixed_t radius, uint32_t tint, uint32_t border,
        wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      if (thickness <= 0 || thickness > wl_fixed_from_int(32)) {
        return;
      }
      Material m{};
      m.frame = logical(thickness);
      m.radius = logical(radius);
      setBody(
          resource, m, 0, 0, 0, 0, 0, tint, border, borderWidth, shadowAlpha, blur, 1.0F, Corners::Automatic,
          Role::Frame
      );
    }

    void setBarBody(
        wl_client*, wl_resource* resource, int32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height, wl_fixed_t tl, wl_fixed_t tr, wl_fixed_t br, wl_fixed_t bl, uint32_t concave, uint32_t tint,
        uint32_t border, wl_fixed_t borderWidth, wl_fixed_t shadowAlpha, uint32_t blur
    ) {
      if (concave > 1 || std::min({tl, tr, br, bl}) < 0) {
        return;
      }
      Material m{};
      m.corners[0] = logical(tl);
      m.corners[1] = logical(tr);
      m.corners[2] = logical(br);
      m.corners[3] = logical(bl);
      setBody(
          resource, m, edge, x, y, width, height, tint, border, borderWidth, shadowAlpha, blur, 1.0F,
          concave ? Corners::Automatic : Corners::Convex
      );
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
          .set_frame = setFrame,
          .set_bar_body = setBarBody,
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

    Surface* frameOwner(DesktopOutput& output) {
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
        if (!pixman_region32_union_rect(&pixels, &pixels, x, y, w, h)) {
          throw std::bad_alloc{};
        }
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

      void damage(DesktopOutput& output) {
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

    void show(
        DesktopOutput& output, wlr_scene_tree* tree, Surface& item, Material m, int width, int height,
        const Outline* outline = nullptr, Region* partition = nullptr
    ) {
      const auto& blur = config().appearance.blur;
      m.blur = m.blur && blur.enabled && blur.clientRequests && m.tint[3] < 1;
      m.frame = std::min(m.frame, 0.5F * static_cast<float>(std::min(width, height)));
      if (item.mask && !outline) {
        item.hide();
      }
      if (!ensureNode(item, tree)) {
        return;
      }
      auto* node = item.node;
      wlr_scene_blur_set_alpha(node, item.state().opacity);
      wlr_scene_node_set_position(&node->node, -tree->node.x, -tree->node.y);
      const auto& old = node->shell;
      const bool panelOnly = node->has_shell_material && sameBase(old, m);
      if (!outline
          && panelOnly
          && node->width == width
          && node->height == height
          && old.panel_start == m.panel_start
          && old.panel_end == m.panel_end
          && old.depth == m.depth
          && old.panel_radius == m.panel_radius) {
        return;
      }
      Region clip(width, height);
      Region damage(width, height);
      if (outline) {
        if (!item.mask) {
          item.mask = std::make_unique<ShellMask>();
        }
        const auto& pixels = partition->pixels;
        if (!item.mask->update(output.wlr(), *outline, pixels, m, damage.pixels)) {
          item.hide();
          wl_client_post_no_memory(wl_resource_get_client(item.synced.surface->resource));
          return;
        }
        if (!panelOnly || !old.tile_count) {
          if (!pixman_region32_copy(&damage.pixels, &pixels)) {
            throw std::bad_alloc{};
          }
        } else {
          if (!pixman_region32_intersect(&damage.pixels, &damage.pixels, &pixels)) {
            throw std::bad_alloc{};
          }
        }
      } else {
        clip.include(m);
        partition = &clip;
        if (node->has_shell_material) {
          damage.include(old, panelOnly);
          damage.include(m, panelOnly);
        }
      }
      damage.damage(output);
      wlr_scene_blur_set_shell_material(node, &m);
      if (!wlr_scene_node_set_clip_region(&node->node, &partition->pixels)) {
        item.hide();
        wl_client_post_no_memory(wl_resource_get_client(item.synced.surface->resource));
        return;
      }
      wlr_scene_blur_set_size(node, width, height);
      wlr_scene_node_set_enabled(&node->node, true);
    }

    bool unobstructed(
        wlr_scene_node* lower, wlr_scene_node* upper, const Material& moved, int width, int height, bool panelOnly,
        std::span<wlr_scene_node* const> members = {}
    ) {
      if (lower->link.next == &upper->link) {
        return true;
      }
      Region bounds(width, height);
      bounds.include(moved, panelOnly);
      for (auto* link = lower->link.next; link != &upper->link; link = link->next) {
        wlr_scene_node* node;
        node = wl_container_of(link, node, link);
        if (!node->enabled || std::ranges::contains(members, node)) {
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
        if (!pixman_region32_intersect(&occupied.pixels, &occupied.pixels, &bounds.pixels)
            || pixman_region32_not_empty(&occupied.pixels)) {
          return false;
        }
      }
      return true;
    }

    struct Entry {
      wlr_scene_node* node;
      LayerSurface* layer;
      Surface* anchor;
      Surface* source;
      Material material;
      Body body{};
      Entry* group{};
      bool absorbed{};
    };

    void attach(Entry& lower, std::span<Entry> above, int width, int height) {
      const bool barFirst = lower.source->state().role == Role::Bar;
      for (auto& upper : above) {
        if (upper.node->parent != lower.node->parent) {
          break;
        }
        if (upper.absorbed || upper.layer->captureBlocked() != lower.layer->captureBlocked()) {
          continue;
        }
        auto& bar = barFirst ? lower : upper;
        auto& panel = barFirst ? upper : lower;
        if (bar.source->state().role != Role::Bar
            || panel.source->state().role != Role::Panel
            || panel.source->state().host != bar.source->id) {
          continue;
        }
        auto combined = bar.material;
        if (join(combined, panel.material)
            && unobstructed(lower.node, upper.node, barFirst ? combined : upper.material, width, height, barFirst)) {
          lower.source = bar.source;
          lower.material = combined;
          upper.absorbed = true;
          upper.anchor->hide();
          return;
        }
      }
    }

    void showIndependent(DesktopOutput& output, Entry& entry, int width, int height) {
      auto m = entry.material;
      if (entry.source->state().role == Role::Panel) {
        if (m.depth <= 0) {
          entry.anchor->hide();
          return;
        }
        m.detached = true;
        m.reveal = m.depth;
        const bool horizontal = m.edge < 2;
        if (m.depth >= (horizontal ? m.height : m.width)) {
          m.reveal += padding(m, horizontal ? m.shadow_y : m.shadow_x);
        }
        m.depth = 0;
      }
      show(output, entry.layer->scene()->tree, *entry.anchor, m, width, height);
    }

    Body panelBody(const Material& m) {
      const bool horizontal = m.edge < 2;
      const float near = horizontal ? m.y : m.x;
      const float start = m.edge % 2 ? near - m.depth : near + (horizontal ? m.height : m.width);
      const float r = std::min({m.panel_radius, m.depth / 2, (m.panel_end - m.panel_start) / 2});
      return horizontal ? Body{m.panel_start, start, m.panel_end, start + m.depth, {r, r, r, r}, true}
                        : Body{start, m.panel_start, start + m.depth, m.panel_end, {r, r, r, r}, true};
    }

    bool sharesMaterial(const Entry& a, const Entry& b) {
      return wl_resource_get_client(a.source->synced.surface->resource)
          == wl_resource_get_client(b.source->synced.surface->resource)
          && a.layer->captureBlocked() == b.layer->captureBlocked();
    }

    bool connected(const Entry& a, const Entry& b, int width, int height) {
      if (!sharesMaterial(a, b)) {
        return false;
      }
      if (a.material.frame || b.material.frame) {
        const auto& rect = a.material.frame ? b.body : a.body;
        const double f = std::max(a.material.frame, b.material.frame);
        return rect.left <= f || rect.top <= f || rect.right >= width - f || rect.bottom >= height - f;
      }
      return touches(a.body, b.body);
    }

    Entry* root(Entry& entry) {
      auto* current = &entry;
      while (current != current->group) {
        current->group = current->group->group;
        current = current->group;
      }
      return current;
    }

    void showGroup(DesktopOutput& output, std::span<Entry> entries, Entry* group, int width, int height) {
      std::vector<Entry*> parts;
      std::vector<wlr_scene_node*> members;
      std::vector<Body> bodies, obstacles;
      Entry* paint = nullptr;
      for (auto& entry : entries) {
        if (entry.group != group) {
          if (entry.group && !entry.material.frame && sharesMaterial(entry, *group)) {
            obstacles.push_back(entry.body);
          }
          continue;
        }
        members.push_back(entry.node);
        parts.push_back(&entry);
        if (!paint || entry.material.frame || (!paint->material.frame && entry.source->id < paint->source->id)) {
          paint = &entry;
        }
      }
      const auto& rect = paint->body;
      if (parts.size() == 1
          && !paint->material.frame
          && rect.left > 0
          && rect.top > 0
          && rect.right < width
          && rect.bottom < height) {
        showIndependent(output, *paint, width, height);
        return;
      }

      auto style = paint->material;
      style.x = style.y = style.width = style.height = style.depth = 0;
      style.edge = 0;
      std::ranges::fill(style.corners, 0.0F);
      int pixelWidth, pixelHeight;
      wlr_output_transformed_resolution(output.wlr(), &pixelWidth, &pixelHeight);
      const double w = pixelWidth / static_cast<double>(output.wlr()->scale);
      const double h = pixelHeight / static_cast<double>(output.wlr()->scale);
      // Align all coincident endpoints to the same physical edge, including the far side of the frame.
      const auto align = [&](Body b) {
        const auto snap = [f = style.frame](double value, double logical, double actual) {
          if (logical == actual || value <= f) {
            return value;
          }
          if (value >= logical - f) {
            return value - (logical - actual);
          }
          return f + (value - f) * (actual - 2 * f) / (logical - 2 * f);
        };
        b.left = snap(b.left, width, w);
        b.right = snap(b.right, width, w);
        b.top = snap(b.top, height, h);
        b.bottom = snap(b.bottom, height, h);
        return b;
      };
      std::ranges::transform(obstacles, obstacles.begin(), align);
      auto sources = parts;
      std::ranges::sort(sources, {}, [](const Entry* e) { return e->source->id; });
      for (auto* part : sources) {
        if (!part->material.frame) {
          bodies.push_back(align(part->body));
        }
      }
      const auto barCount = bodies.size();
      for (auto* part : sources) {
        if (part->material.depth > 0) {
          bodies.push_back(align(panelBody(part->material)));
        }
      }
      const auto outline = buildOutline(bodies, w, h, style.frame, style.radius, obstacles, bodies.size() - barCount);
      Region assigned(width, height);
      // Backings may move below their own content, never across a layer or an obstructing surface.
      for (auto end = parts.size(); end > 0;) {
        auto start = end - 1;
        while (start > 0 && parts[start - 1]->node->parent == parts[start]->node->parent) {
          auto* lower = parts[start - 1]->node;
          if (lower->link.next != &parts[start]->node->link
              && !std::ranges::all_of(std::span(parts).subspan(start, end - start), [&](const Entry* upper) {
                   return unobstructed(lower, upper->node, upper->material, width, height, false, members);
                 })) {
            break;
          }
          --start;
        }
        auto& anchor = *parts[start];
        Region clip(width, height);
        for (auto i = start; i < end; ++i) {
          auto& part = *parts[i];
          if (i != start) {
            part.anchor->hide();
          }
          clip.include(part.material);
          // A flare only touches its bar at the aligned, fixed-point edge.
          const auto b = align(part.body).onOutlineGrid();
          for (const auto& bend : outline.bends()) {
            if (!part.material.frame
                && (b.left > bend.right || b.right < bend.left || b.top > bend.bottom || b.bottom < bend.top)) {
              continue;
            }
            const float dx = padding(style, style.shadow_x), dy = padding(style, style.shadow_y);
            clip.add(bend.left - dx, bend.top - dy, bend.right + dx, bend.bottom + dy);
          }
        }
        if (output.wlr()->scale < 0.5F) {
          // One logical pixel of padding no longer covers the half physical pixel of antialiasing.
          wlr_region_expand(&clip.pixels, &clip.pixels, 1);
        }
        if (start && style.frame && anchor.node->parent != paint->node->parent) {
          const int f = static_cast<int>(style.frame);
          if (!pixman_region32_intersect_rect(&clip.pixels, &clip.pixels, f, f, width - 2 * f, height - 2 * f)) {
            throw std::bad_alloc{};
          }
          for (auto i = start; i < end; ++i) {
            const auto& b = parts[i]->body;
            clip.add(b.left, b.top, b.right, b.bottom);
          }
        }
        if (!pixman_region32_subtract(&clip.pixels, &clip.pixels, &assigned.pixels)) {
          throw std::bad_alloc{};
        }
        if (pixman_region32_not_empty(&clip.pixels)) {
          show(output, anchor.layer->scene()->tree, *anchor.anchor, style, width, height, &outline, &clip);
          if (start && !pixman_region32_union(&assigned.pixels, &assigned.pixels, &clip.pixels)) {
            throw std::bad_alloc{};
          }
        } else {
          anchor.anchor->hide();
        }
        end = start;
      }
    }
  } // namespace

  bool init(wl_display* display) {
    return wl_global_create(display, &umbriel_shell_material_manager_v1_interface, 3, nullptr, bind) != nullptr;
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

  void reserve(DesktopOutput& output, const wlr_box& area, wlr_box& usable) {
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

  void update(DesktopOutput& output) {
    int width, height;
    wlr_output_transformed_resolution(output.wlr(), &width, &height);
    if (width <= 0 || height <= 0) {
      return;
    }
    width = static_cast<int>(std::ceil(static_cast<double>(width) / output.wlr()->scale));
    height = static_cast<int>(std::ceil(static_cast<double>(height) / output.wlr()->scale));
    auto* frame = frameOwner(output);
    std::vector<Entry> entries;
    try {
      for (auto level : layers | std::views::reverse) {
        wlr_scene_node* node;
        wl_list_for_each(node, &output.layerTree(level)->children, link) {
          auto* layer = layerFor(node);
          auto* item = member(layer);
          if (!item) {
            continue;
          }
          const auto role = item->state().role;
          int x, y;
          if (!layer->mapped()
              || !drawsMaterial(role)
              || (role == Role::Frame && item != frame)
              || node->x == std::numeric_limits<int>::min()
              || node->y == std::numeric_limits<int>::min()
              || !wlr_scene_node_coords(node, &x, &y)) {
            item->hide();
            continue;
          }
          entries.push_back({node, layer, item, item, placed(*item, *node, frame)});
        }
      }
      for (std::size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        if (entry.absorbed) {
          continue;
        }
        const auto role = entry.source->state().role;
        if (role == Role::Bar || role == Role::Panel) {
          attach(entry, std::span(entries).subspan(i + 1), width, height);
        }
        const auto mode = entry.source->state().corners;
        if (mode == Corners::Explicit) {
          showIndependent(output, entry, width, height);
          continue;
        }
        auto& m = entry.material;
        if (m.frame) {
          m.frame = std::min(m.frame, 0.5F * static_cast<float>(std::min(width, height)));
        } else {
          entry.body = {
              std::max(0.0F, m.x),
              std::max(0.0F, m.y),
              std::min<float>(width, m.x + m.width),
              std::min<float>(height, m.y + m.height),
              {m.corners[0], m.corners[1], m.corners[2], m.corners[3]},
              mode == Corners::Automatic
          };
          if (entry.body.right <= entry.body.left || entry.body.bottom <= entry.body.top) {
            entry.anchor->hide();
            continue;
          }
        }
        entry.group = &entry;
        for (auto& prev : std::span(entries).first(i)) {
          if (prev.group && connected(prev, entry, width, height)) {
            root(prev)->group = &entry;
          }
        }
      }
      for (auto& entry : entries) {
        if (entry.group) {
          entry.group = root(entry);
        }
      }
      for (auto& entry : entries) {
        if (entry.group == &entry) {
          showGroup(output, entries, &entry, width, height);
        }
      }
    } catch (const std::bad_alloc&) {
      for (auto& entry : entries) {
        entry.anchor->hide();
      }
      if (!entries.empty()) {
        wl_client_post_no_memory(wl_resource_get_client(entries.front().anchor->synced.surface->resource));
      }
    }
  }
} // namespace umbriel::shellMaterial
