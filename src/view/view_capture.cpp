#include "view/view_capture.h"

#include "core/log.h"
#include "scene/desktop_output.h"
#include "server/color_manager.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  ViewCapture::ViewCapture(View& view, ColorManager* colors) : m_view(view), m_scene(wlr_scene_create()) {
    if (m_scene != nullptr && colors != nullptr && !colors->registerScene(m_scene)) {
      kLog.error("failed to register window capture color resolver");
      wlr_scene_node_destroy(&m_scene->tree.node);
      m_scene = nullptr;
    }
    if (m_scene == nullptr) {
      return;
    }
    m_scene->restack_xwayland_surfaces = false;
    if (wlr_xdg_toplevel* toplevel = m_view.toplevel()) {
      wlr_scene_xdg_surface_create(&m_scene->tree, toplevel->base);
    } else {
      wlr_scene_subsurface_tree_create(&m_scene->tree, m_view.rootSurface());
    }
  }

  ViewCapture::~ViewCapture() { close(); }

  wlr_scene_tree* ViewCapture::tree() const { return m_scene != nullptr ? &m_scene->tree : nullptr; }

  void ViewCapture::setClip(const wlr_box& clip) {
    if (m_scene == nullptr) {
      return;
    }
    wlr_scene_subsurface_tree_set_clip(&m_scene->tree.node, &clip);
    for (const auto& entry : m_sources) {
      if (!entry->revoked) {
        umbrielfx_scene_capture_source_refresh(entry->source);
      }
    }
  }

  ViewCapture::Source* ViewCapture::liveSource(const wl_client* client) const {
    const auto it = std::ranges::find_if(m_sources, [client](const auto& entry) {
      return entry->client == client && !entry->revoked;
    });
    return it != m_sources.end() ? it->get() : nullptr;
  }

  wlr_ext_image_capture_source_v1*
  ViewCapture::requestSource(wl_client* client, wl_event_loop* loop, wlr_allocator* allocator, wlr_renderer* renderer) {
    ScaleClient& settings = scaleClient(client);
    wl_client* owner = settings.controller ? client : nullptr;
    Source* source = liveSource(owner);
    if (source == nullptr) {
      // Retain reusable source resources and live sessions, but reclaim abandoned
      // sources before allocating another scene output.
      for (size_t i = 0; i < m_sources.size();) {
        if (!umbrielfx_scene_capture_source_destroy_if_unused(m_sources[i]->source)) {
          ++i;
        }
      }
      if (m_scene == nullptr) {
        return nullptr;
      }
      if (owner != nullptr
          && liveSource(nullptr) == nullptr
          && wl_list_length(&m_scene->outputs) >= UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS - 1) {
        kLog.warn("window capture source limit reached; reserving a source for native capture");
        return nullptr;
      }
      auto entry = std::make_unique<Source>();
      entry->owner = this;
      entry->client = owner;
      entry->factor = owner != nullptr ? settings.factor : 1.0F;
      entry->source =
          wlr_ext_image_capture_source_v1_create_with_scene_node(&m_scene->tree.node, loop, allocator, renderer);
      if (entry->source == nullptr) {
        return nullptr;
      }
      entry->sourceDestroy.notify = onSourceDestroy;
      wl_signal_add(&entry->source->events.destroy, &entry->sourceDestroy);
      if (entry->client != nullptr) {
        entry->clientDestroy.notify = onClientDestroy;
        wl_client_add_destroy_listener(entry->client, &entry->clientDestroy);
      }
      source = m_sources.emplace_back(std::move(entry)).get();
    }

    settings.sourceRequested = true;
    setClip(m_view.committedContentBox());
    syncScale(*source);
    return source->source;
  }

  bool ViewCapture::has(const wlr_ext_image_capture_source_v1* source) const {
    return std::ranges::any_of(m_sources, [source](const auto& entry) { return entry->source == source; });
  }

  void ViewCapture::initRender(wlr_allocator* allocator, wlr_renderer* renderer) const {
    for (const auto& entry : m_sources) {
      umbrielfx_scene_capture_source_init_render(entry->source, allocator, renderer);
    }
  }

  void ViewCapture::revoke() {
    for (const auto& entry : m_sources) {
      entry->revoked = true;
      umbrielfx_scene_capture_source_revoke(entry->source);
    }
  }

  void ViewCapture::close() {
    for (const auto& entry : m_sources) {
      wl_list_remove(&entry->sourceDestroy.link);
      if (entry->client != nullptr) {
        wl_list_remove(&entry->clientDestroy.link);
      }
      umbrielfx_scene_capture_source_revoke(entry->source);
    }
    m_sources.clear();
    for (const auto& client : m_scaleClients) {
      wl_list_remove(&client->destroy.link);
    }
    m_scaleClients.clear();
    if (wlr_scene* scene = std::exchange(m_scene, nullptr)) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
  }

  void ViewCapture::syncScale(const Source& source) const {
    if (DesktopOutput* output = m_view.currentOutput()) {
      umbrielfx_scene_capture_source_set_scale(source.source, output->wlr()->scale * source.factor);
    }
  }

  void ViewCapture::syncScale() const {
    for (const auto& entry : m_sources) {
      syncScale(*entry);
    }
  }

  ViewCapture::ScaleClient& ViewCapture::scaleClient(wl_client* client) {
    const auto existing = std::ranges::find(m_scaleClients, client, [](const auto& entry) { return entry->client; });
    if (existing != m_scaleClients.end()) {
      return **existing;
    }
    auto entry = std::make_unique<ScaleClient>();
    entry->owner = this;
    entry->client = client;
    entry->destroy.notify = onScaleClientDestroy;
    wl_client_add_destroy_listener(client, &entry->destroy);
    return *m_scaleClients.emplace_back(std::move(entry));
  }

  bool ViewCapture::addScaleController(wl_client* client, float factor) {
    ScaleClient& settings = scaleClient(client);
    if (settings.controller || settings.sourceRequested) {
      return false;
    }
    settings.factor = factor > 0.0F ? factor : 1.0F;
    settings.controller = true;
    return true;
  }

  void ViewCapture::setScaleFactor(wl_client* client, float factor) {
    const float normalized = factor > 0.0F ? factor : 1.0F;
    scaleClient(client).factor = normalized;
    if (Source* source = liveSource(client)) {
      source->factor = normalized;
      syncScale(*source);
    }
  }

  void ViewCapture::removeScaleController(wl_client* client) {
    const auto settings = std::ranges::find_if(m_scaleClients, [client](const auto& entry) {
      return entry->client == client && entry->controller;
    });
    if (settings == m_scaleClients.end()) {
      return;
    }
    if (Source* source = liveSource(client)) {
      source->factor = 1.0F;
      syncScale(*source);
    }
    (*settings)->controller = false;
    (*settings)->factor = 1.0F;
  }

  void ViewCapture::onSourceDestroy(wl_listener* listener, void* /*data*/) {
    Source* source = wl_container_of(listener, source, sourceDestroy); // NOLINT(modernize-use-auto)
    ViewCapture* self = source->owner;
    wl_list_remove(&source->sourceDestroy.link);
    if (source->client != nullptr) {
      wl_list_remove(&source->clientDestroy.link);
    }
    std::erase_if(self->m_sources, [source](const auto& entry) { return entry.get() == source; });
    if (self->m_view.mapped()) {
      self->m_view.refreshStateRuleEffects();
    }
  }

  void ViewCapture::onClientDestroy(wl_listener* listener, void* /*data*/) {
    Source* source = wl_container_of(listener, source, clientDestroy); // NOLINT(modernize-use-auto)
    wl_list_remove(&source->clientDestroy.link);
    source->client = nullptr;
    source->revoked = true;
    umbrielfx_scene_capture_source_revoke(source->source);
  }

  void ViewCapture::onScaleClientDestroy(wl_listener* listener, void* /*data*/) {
    ScaleClient* client = wl_container_of(listener, client, destroy); // NOLINT(modernize-use-auto)
    ViewCapture* self = client->owner;
    wl_list_remove(&client->destroy.link);
    std::erase_if(self->m_scaleClients, [client](const auto& entry) { return entry.get() == client; });
  }

} // namespace umbriel
