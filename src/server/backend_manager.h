#pragma once

#include "config/config.h"

#include <functional>
#include <memory>
#include <string_view>

struct wl_display;
struct wlr_backend;
struct wlr_renderer;
struct wlr_session;

namespace umbriel {

  // Owns backend selection, hotplug handling, and the GPU exclusions fixed at startup.
  class BackendManager {
  public:
    [[nodiscard]] static std::unique_ptr<BackendManager> create(wl_display* display, const Config::Drm& config);
    ~BackendManager();

    BackendManager(const BackendManager&) = delete;
    BackendManager& operator=(const BackendManager&) = delete;

    wlr_backend* backend() const;
    wlr_session* session() const;
    bool native() const;
    [[nodiscard]] wlr_renderer* createRenderer();
    [[nodiscard]] bool verifyOpenDevices(std::string_view context);
    void markStarted();
    void setDrmBackendRemovedHandler(std::function<void(const wlr_backend*)> handler);

  private:
    class Impl;
    explicit BackendManager(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
  };

} // namespace umbriel
