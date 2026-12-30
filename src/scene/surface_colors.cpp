#include "scene/surface_colors.h"

#include "color-management-v1-server-protocol.h"
#include "scene/color_description.h"
#include "wlr.h"

#include <new>
#include <utility>

namespace umbriel {

  namespace {

    struct ColorState {
      ColorDescription description;
      bool set = false;
    };

    // Color-object destruction is immediate and need not be followed by a
    // surface commit. Include disabled trees so revealing a hidden surface
    // cannot revive a description whose protocol object has gone away.
    void refreshColor(wlr_scene_node* node, wlr_surface* surface) {
      if (node->type == WLR_SCENE_NODE_BUFFER) {
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
        if (sceneSurface != nullptr && sceneSurface->surface == surface) {
          wlr_scene_surface_update_color(sceneSurface);
        }
      } else if (node->type == WLR_SCENE_NODE_TREE) {
        wlr_scene_node* child;
        wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) { refreshColor(child, surface); }
      }
    }

  } // namespace

  struct SurfaceColors::Surface {
    SurfaceColors* owner = nullptr;
    wlr_surface* surface = nullptr;
    wlr_surface_synced synced{};
    ColorState pending;
    ColorState current;
    ColorState applied;
    wl_listener commit{};
    wl_listener map{};
    wl_listener unmap{};
    wl_listener destroy{};
  };

  struct SurfaceColors::Scene {
    SurfaceColors* owner = nullptr;
    wlr_scene* scene = nullptr;
    wl_listener destroy{};
  };

  SurfaceColors::SurfaceColors(std::function<void(wlr_surface*)> changed) : m_changed(std::move(changed)) {}

  SurfaceColors::~SurfaceColors() {
    while (!m_scenes.empty()) {
      unregisterScene(m_scenes.begin()->first);
    }
    while (!m_surfaces.empty()) {
      untrack(m_surfaces.begin()->first);
    }
  }

  bool SurfaceColors::registerScene(wlr_scene* scene) {
    if (m_scenes.contains(scene)) {
      return true;
    }
    if (!wlr_scene_set_surface_color_resolver(scene, resolve, this)) {
      return false;
    }
    auto entry = std::make_unique<Scene>();
    entry->owner = this;
    entry->scene = scene;
    entry->destroy.notify = onSceneDestroy;
    wl_signal_add(&scene->tree.node.events.destroy, &entry->destroy);
    m_scenes.emplace(scene, std::move(entry));
    return true;
  }

  void SurfaceColors::unregisterScene(wlr_scene* scene) {
    const auto found = m_scenes.find(scene);
    wl_list_remove(&found->second->destroy.link);
    wlr_scene_set_surface_color_resolver(scene, nullptr, nullptr);
    m_scenes.erase(found);
  }

  void SurfaceColors::onSceneDestroy(wl_listener* listener, void* /*data*/) {
    Scene* entry = nullptr;
    entry = wl_container_of(listener, entry, destroy);
    entry->owner->unregisterScene(entry->scene);
  }

  bool SurfaceColors::track(wlr_surface* surface) {
    // The description owns its ICC payload through a shared_ptr, so every state copy has to be a real copy.
    // wlroots memcpys a synchronized state when `move_state` is null (types/wlr_compositor.c, the cached-commit
    // path) and frees cached states itself, so `finish_state` releases the payload without ending the object;
    // pending and current are surface members whose destructors run afterwards.
    //
    // `move_state` copies rather than moves: wlroots reuses `surface->pending` across commits (it moves pending
    // into current and never re-initializes the synced member), so emptying the source would drop the payload on
    // the next commit. The copy's reference keeps both states owning valid bytes until finish_state releases one.
    // Every owning member is released there: the states are placement-new'd and finish_state is the only hook
    // wlroots runs before freeing the storage, so an unreleased member would never reach its destructor.
    static const wlr_surface_synced_impl syncedImplementation{
        .state_size = sizeof(ColorState),
        .init_state = [](void* state) { new (state) ColorState{}; },
        .finish_state = [](void* state) { static_cast<ColorState*>(state)->description = {}; },
        .move_state = [](void* dst,
                         void* src) { *static_cast<ColorState*>(dst) = *static_cast<const ColorState*>(src); },
        .commit = nullptr,
    };
    auto entry = std::make_unique<Surface>();
    entry->owner = this;
    entry->surface = surface;
    if (!wlr_surface_synced_init(&entry->synced, surface, &syncedImplementation, &entry->pending, &entry->current)) {
      return false;
    }
    entry->commit.notify = onCommit;
    wl_signal_add(&surface->events.commit, &entry->commit);
    entry->map.notify = onMap;
    wl_signal_add(&surface->events.map, &entry->map);
    entry->unmap.notify = onUnmap;
    wl_signal_add(&surface->events.unmap, &entry->unmap);
    entry->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &entry->destroy);
    m_surfaces.emplace(surface, std::move(entry));
    return true;
  }

  void SurfaceColors::stage(wlr_surface* surface, const ColorDescription& description) {
    ColorState& pending = m_surfaces.at(surface)->pending;
    pending.description = description;
    pending.set = true;
  }

  void SurfaceColors::unstage(wlr_surface* surface) {
    // Readers gate on `set`, but the payload would otherwise stay charged to
    // the client's budget until something overwrote it: a client cycling
    // set/unset would run out of budget with no bytes in use.
    m_surfaces.at(surface)->pending = {};
  }

  void SurfaceColors::untrack(wlr_surface* surface) {
    const auto found = m_surfaces.find(surface);
    Surface& entry = *found->second;
    wl_list_remove(&entry.commit.link);
    wl_list_remove(&entry.map.link);
    wl_list_remove(&entry.unmap.link);
    wl_list_remove(&entry.destroy.link);
    wlr_surface_synced_finish(&entry.synced);
    m_surfaces.erase(found);
  }

  void SurfaceColors::release(wlr_surface* surface) {
    untrack(surface);
    for (const auto& scene : m_scenes) {
      refreshColor(&scene.first->tree.node, surface);
    }
    m_changed(surface);
  }

  void SurfaceColors::onCommit(wl_listener* listener, void* /*data*/) {
    Surface* entry = nullptr;
    entry = wl_container_of(listener, entry, commit);
    const bool changed = entry->current.set != entry->applied.set
        || (entry->current.set && !colorDescriptionsEqual(entry->current.description, entry->applied.description));
    entry->applied = entry->current;
    if (changed) {
      entry->owner->m_changed(entry->surface);
    }
  }

  void SurfaceColors::onMap(wl_listener* listener, void* /*data*/) {
    Surface* entry = nullptr;
    entry = wl_container_of(listener, entry, map);
    entry->owner->m_changed(entry->surface);
  }

  void SurfaceColors::onUnmap(wl_listener* listener, void* /*data*/) {
    Surface* entry = nullptr;
    entry = wl_container_of(listener, entry, unmap);
    entry->owner->m_changed(entry->surface);
  }

  void SurfaceColors::onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    Surface* entry = nullptr;
    entry = wl_container_of(listener, entry, destroy);
    entry->owner->untrack(entry->surface);
  }

  const ColorDescription* SurfaceColors::description(wlr_surface* surface) const {
    const auto found = m_surfaces.find(surface);
    return found != m_surfaces.end() && found->second->current.set ? &found->second->current.description : nullptr;
  }

  const ColorDescription* SurfaceColors::hdrDescription(wlr_surface* root) const {
    struct Context {
      const SurfaceColors* colors;
      const ColorDescription* found = nullptr;
    } context{.colors = this};
    wlr_surface_for_each_surface(
        root,
        [](wlr_surface* candidate, int, int, void* data) {
          auto* context = static_cast<Context*>(data);
          if (context->found != nullptr) {
            return;
          }
          const ColorDescription* description = context->colors->description(candidate);
          if (description != nullptr && colorDescriptionRequestsHdrOutput(*description)) {
            context->found = description;
          }
        },
        &context
    );
    return context.found;
  }

  void SurfaceColors::resolve(wlr_surface* surface, wlr_scene_surface_color_state* state, void* data) {
    const ColorDescription* committed = static_cast<const SurfaceColors*>(data)->description(surface);
    if (committed == nullptr) {
      return;
    }
    const ColorDescription& description = *committed;
    state->transfer_function = bufferTransferFunction(description);
    // The advertised curve decodes exactly: an exponent or sampled table
    // replaces the named stage instead of being snapped to the nearest one.
    state->transfer_function_power = description.tfPower;
    state->decode_transform = description.decodeTransform.get();
    state->primaries = description.data.primaries_named != 0
        ? wlr_color_manager_v1_primaries_to_wlr(
              static_cast<wp_color_manager_v1_primaries>(description.data.primaries_named)
          )
        : WLR_COLOR_NAMED_PRIMARIES_SRGB;
    state->custom_primaries = description.data.primaries_named == 0 ? &description.customPrimaries : nullptr;
    state->luminances = description.customLuminances
        ? wlr_color_luminances{description.luminances.min, description.luminances.max, description.luminances.reference}
        : wlr_color_luminances{};
    state->absolute_luminance = description.absoluteLuminance;
    state->luminance_multiplier = description.luminanceMultiplier;
  }

  void SurfaceColors::apply(wlr_surface* surface, wlr_scene_buffer* buffer) const {
    if (surface == nullptr || buffer == nullptr || !tracks(surface)) {
      return;
    }
    wlr_scene_surface_color_state state{
        .transfer_function = static_cast<wlr_color_transfer_function>(0),
        .primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB,
        .luminance_multiplier = 1.0F,
        .custom_primaries = nullptr,
        .luminances = {},
        .absolute_luminance = false,
        .transfer_function_power = 0.0F,
        .decode_transform = nullptr,
    };
    resolve(surface, &state, const_cast<SurfaceColors*>(this));
    wlr_scene_buffer_set_transfer_function(buffer, state.transfer_function);
    wlr_scene_buffer_set_transfer_function_power(buffer, state.transfer_function_power);
    wlr_scene_buffer_set_decode_transform(buffer, state.decode_transform);
    wlr_scene_buffer_set_primaries(buffer, state.primaries);
    wlr_scene_buffer_set_custom_primaries(buffer, state.custom_primaries);
    wlr_scene_buffer_set_luminances(buffer, &state.luminances, state.absolute_luminance);
    wlr_scene_buffer_set_luminance_multiplier(buffer, state.luminance_multiplier);
  }

} // namespace umbriel
