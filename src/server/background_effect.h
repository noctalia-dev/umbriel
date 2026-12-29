#pragma once

#include <memory>
#include <pixman.h>

struct wl_display;
struct wl_global;
struct wlr_surface;

namespace umbriel {

  // Advertises ext_background_effect_manager_v1 and tracks the blur region each
  // surface asks for. set_blur_region is double-buffered: the request lands in
  // pending state and wl_surface.commit publishes it to current state.
  //
  // The manager owns no scene nodes. Owners of a surface's backdrop blur read
  // region() and supply it as coverage for the blur node they already manage.
  class BackgroundEffectManager {
  public:
    BackgroundEffectManager(wl_display* display, bool blurAvailable);
    ~BackgroundEffectManager();

    BackgroundEffectManager(const BackgroundEffectManager&) = delete;
    BackgroundEffectManager& operator=(const BackgroundEffectManager&) = delete;

    wl_global* global() const;

    // Advertises or withdraws the blur capability to every bound client; a
    // withdrawn capability means requests are not applied.
    void setBlurAvailable(bool available);

    // Committed blur region in surface-local coordinates, nullptr when the
    // surface has no effect object. An empty region (the initial one, or after
    // a NULL region) still belongs to the client: it asked for no blur. The
    // returned region belongs to the surface's current state and stays valid
    // until that state is replaced or the surface is destroyed.
    const pixman_region32_t* region(wlr_surface* surface);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace umbriel
