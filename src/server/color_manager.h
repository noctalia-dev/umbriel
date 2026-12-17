#pragma once

#include <memory>

struct wl_global;
struct wlr_image_description_v1_data;
struct wlr_scene;
struct wlr_scene_buffer;
struct wlr_surface;

namespace umbriel {

  class Server;
  struct ColorDescription;

  class ColorManager {
  public:
    explicit ColorManager(Server& server);
    ~ColorManager();

    ColorManager(const ColorManager&) = delete;
    ColorManager& operator=(const ColorManager&) = delete;

    bool valid() const;
    wl_global* global() const;
    // The surface's whole committed description: its protocol data plus the
    // custom primaries and ICC payload the bare data cannot carry.
    const ColorDescription* surfaceDescription(wlr_surface* surface) const;
    bool surfaceRequiresHdrOutput(wlr_surface* surface) const;
    // Register before adding surfaces. Scene destruction removes the registration.
    [[nodiscard]] bool registerScene(wlr_scene* scene);
    // For raw scene-buffer copies (overview cards, mirrors, snapshots), which sit outside the surface resolver.
    void applySurfaceDescriptionToBuffer(wlr_surface* surface, wlr_scene_buffer* buffer) const;
    void updatePreferredDescriptions();

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace umbriel
