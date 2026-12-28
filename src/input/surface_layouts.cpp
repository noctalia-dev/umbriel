#include "input/surface_layouts.h"

#include "wlr.h"

namespace umbriel {

  SurfaceLayoutMemory::~SurfaceLayoutMemory() { clear(); }

  const wlr_addon_interface SurfaceLayoutMemory::addonImpl = {
      .name = "umbriel_surface_layout",
      .destroy = onSurfaceDestroy,
  };

  void SurfaceLayoutMemory::destroyEntry(Entry* entry) {
    wlr_addon_finish(&entry->addon);
    entry->owner->m_entries.erase(entry->surface);
    delete entry;
  }

  void SurfaceLayoutMemory::onSurfaceDestroy(wlr_addon* addon) {
    Entry* entry = nullptr;
    entry = wl_container_of(addon, entry, addon);
    destroyEntry(entry);
  }

  void SurfaceLayoutMemory::remember(wlr_surface* surface, std::string_view layout) {
    if (surface == nullptr || layout.empty()) {
      return;
    }
    const auto existing = m_entries.find(surface);
    if (existing != m_entries.end()) {
      existing->second->layout = layout;
      return;
    }
    auto* entry = new Entry{.owner = this, .surface = surface, .layout = std::string(layout), .addon = {}};
    wlr_addon_init(&entry->addon, &surface->addons, this, &addonImpl);
    m_entries.emplace(surface, entry);
  }

  std::optional<std::string_view> SurfaceLayoutMemory::recall(wlr_surface* surface) const {
    if (surface == nullptr) {
      return std::nullopt;
    }
    const auto found = m_entries.find(surface);
    return found == m_entries.end() ? std::nullopt : std::optional<std::string_view>{found->second->layout};
  }

  void SurfaceLayoutMemory::forget(wlr_surface* surface) {
    if (surface == nullptr) {
      return;
    }
    const auto found = m_entries.find(surface);
    if (found != m_entries.end()) {
      destroyEntry(found->second);
    }
  }

  void SurfaceLayoutMemory::clear() {
    while (!m_entries.empty()) {
      destroyEntry(m_entries.begin()->second);
    }
  }

} // namespace umbriel
