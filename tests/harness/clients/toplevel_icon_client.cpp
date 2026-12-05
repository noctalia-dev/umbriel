// Harness helper exercising xdg-toplevel-icon-v1 (producer) and umbriel-toplevel-icon-v1 (observer)
// across initial icon metadata + lazy shm pixel transfer, icon updates, icon clearing, and window closure.

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "umbriel-toplevel-icon-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <drm_fourcc.h>
#include <print>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {
  struct ShmBuffer {
    wl_buffer* resource = nullptr;
    void* pixels = MAP_FAILED;
    size_t size = 0;
  };

  ShmBuffer createSolidBuffer(wl_shm* shm, int width, int height, uint32_t argb) {
    const size_t stride = static_cast<size_t>(width) * sizeof(uint32_t);
    const size_t size = stride * static_cast<size_t>(height);
    const int fd = memfd_create("toplevel-icon-test", MFD_CLOEXEC);
    if (fd < 0) {
      return {};
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
      ::close(fd);
      return {};
    }
    void* mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
      ::close(fd);
      return {};
    }
    auto* px = static_cast<uint32_t*>(mapped);
    std::fill_n(px, static_cast<size_t>(width) * static_cast<size_t>(height), argb);
    wl_shm_pool* pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(size));
    ::close(fd);
    if (pool == nullptr) {
      munmap(mapped, size);
      return {};
    }
    wl_buffer* buffer =
        wl_shm_pool_create_buffer(pool, 0, width, height, static_cast<int32_t>(stride), WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (buffer == nullptr) {
      munmap(mapped, size);
      return {};
    }
    return ShmBuffer{.resource = buffer, .pixels = mapped, .size = size};
  }

  void destroyBuffer(ShmBuffer& buffer) {
    if (buffer.resource != nullptr) {
      wl_buffer_destroy(buffer.resource);
      buffer.resource = nullptr;
    }
    if (buffer.pixels != MAP_FAILED) {
      munmap(buffer.pixels, buffer.size);
      buffer.pixels = MAP_FAILED;
    }
    buffer.size = 0;
  }

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wmBase = nullptr;
    xdg_toplevel_icon_manager_v1* xdgIconManager = nullptr;
    ext_foreign_toplevel_list_v1* extList = nullptr;
    umbriel_toplevel_icon_manager_v1* umbrielIconManager = nullptr;

    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_toplevel* toplevel = nullptr;
    ShmBuffer windowBuffer{};
    bool configured = false;

    ext_foreign_toplevel_handle_v1* foreignHandle = nullptr;
    std::string foreignAppId;
    bool foreignReady = false;

    umbriel_toplevel_icon_v1* iconObserver = nullptr;
    std::string pendingName;
    uint32_t pendingWidth = 0;
    uint32_t pendingHeight = 0;
    uint32_t pendingScale = 0;
    uint32_t pendingFormat = 0;

    std::string committedName;
    uint32_t committedWidth = 0;
    uint32_t committedHeight = 0;
    uint32_t committedScale = 0;
    uint32_t committedFormat = 0;
    int doneCount = 0;

    int pixelsCount = 0;
    uint32_t lastPixel = 0;
    uint32_t lastPixelsWidth = 0;
    uint32_t lastPixelsHeight = 0;
    uint32_t lastPixelsFormat = 0;
    int pixelsFailedCount = 0;
    bool closed = false;
  };

  void wmBasePing(void*, xdg_wm_base* wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }
  constexpr xdg_wm_base_listener kWmBaseListener = {.ping = wmBasePing};

  void xdgSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    auto* state = static_cast<State*>(data);
    xdg_surface_ack_configure(xdgSurface, serial);
    state->configured = true;
  }
  constexpr xdg_surface_listener kXdgSurfaceListener = {.configure = xdgSurfaceConfigure};

  void toplevelConfigure(void*, xdg_toplevel*, int32_t, int32_t, wl_array*) {}
  void toplevelClose(void*, xdg_toplevel*) {}
  void toplevelConfigureBounds(void*, xdg_toplevel*, int32_t, int32_t) {}
  void toplevelWmCapabilities(void*, xdg_toplevel*, wl_array*) {}
  constexpr xdg_toplevel_listener kToplevelListener = {
      .configure = toplevelConfigure,
      .close = toplevelClose,
      .configure_bounds = toplevelConfigureBounds,
      .wm_capabilities = toplevelWmCapabilities,
  };

  void foreignClosed(void*, ext_foreign_toplevel_handle_v1*) {}
  void foreignDone(void* data, ext_foreign_toplevel_handle_v1* handle) {
    auto* state = static_cast<State*>(data);
    if (state->foreignAppId == "toplevel-icon-test" && state->foreignHandle == nullptr) {
      state->foreignHandle = handle;
      state->foreignReady = true;
    }
  }
  void foreignTitle(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  void foreignAppId(void* data, ext_foreign_toplevel_handle_v1*, const char* appId) {
    static_cast<State*>(data)->foreignAppId = appId != nullptr ? appId : "";
  }
  void foreignIdentifier(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  constexpr ext_foreign_toplevel_handle_v1_listener kForeignHandleListener = {
      .closed = foreignClosed,
      .done = foreignDone,
      .title = foreignTitle,
      .app_id = foreignAppId,
      .identifier = foreignIdentifier,
  };

  void extListToplevel(void* data, ext_foreign_toplevel_list_v1*, ext_foreign_toplevel_handle_v1* handle) {
    ext_foreign_toplevel_handle_v1_add_listener(handle, &kForeignHandleListener, data);
  }
  void extListFinished(void*, ext_foreign_toplevel_list_v1*) {}
  constexpr ext_foreign_toplevel_list_v1_listener kExtListListener = {
      .toplevel = extListToplevel,
      .finished = extListFinished,
  };

  void iconName(void* data, umbriel_toplevel_icon_v1*, const char* name) {
    static_cast<State*>(data)->pendingName = name != nullptr ? name : "";
  }
  void iconBufferInfo(
      void* data, umbriel_toplevel_icon_v1*, uint32_t width, uint32_t height, uint32_t scale, uint32_t format
  ) {
    auto* state = static_cast<State*>(data);
    state->pendingWidth = width;
    state->pendingHeight = height;
    state->pendingScale = scale;
    state->pendingFormat = format;
  }
  void iconDone(void* data, umbriel_toplevel_icon_v1*) {
    auto* state = static_cast<State*>(data);
    state->committedName = state->pendingName;
    state->committedWidth = state->pendingWidth;
    state->committedHeight = state->pendingHeight;
    state->committedScale = state->pendingScale;
    state->committedFormat = state->pendingFormat;
    ++state->doneCount;
  }
  void iconPixels(
      void* data, umbriel_toplevel_icon_v1*, int fd, uint32_t width, uint32_t height, uint32_t stride, uint32_t format
  ) {
    auto* state = static_cast<State*>(data);
    const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(height);
    if (fd >= 0 && size >= sizeof(uint32_t)) {
      void* mapped = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
      if (mapped != MAP_FAILED) {
        state->lastPixel = *static_cast<const uint32_t*>(mapped);
        munmap(mapped, size);
      }
    }
    if (fd >= 0) {
      ::close(fd);
    }
    state->lastPixelsWidth = width;
    state->lastPixelsHeight = height;
    state->lastPixelsFormat = format;
    ++state->pixelsCount;
  }
  void iconPixelsFailed(void* data, umbriel_toplevel_icon_v1*) { ++static_cast<State*>(data)->pixelsFailedCount; }
  void iconClosed(void* data, umbriel_toplevel_icon_v1*) { static_cast<State*>(data)->closed = true; }
  constexpr umbriel_toplevel_icon_v1_listener kIconListener = {
      .name = iconName,
      .buffer_info = iconBufferInfo,
      .done = iconDone,
      .pixels = iconPixels,
      .pixels_failed = iconPixelsFailed,
      .closed = iconClosed,
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto* state = static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state->compositor = static_cast<wl_compositor*>(
          wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4U))
      );
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      state->wmBase =
          static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 2U)));
      xdg_wm_base_add_listener(state->wmBase, &kWmBaseListener, state);
    } else if (std::strcmp(interface, xdg_toplevel_icon_manager_v1_interface.name) == 0) {
      state->xdgIconManager = static_cast<xdg_toplevel_icon_manager_v1*>(
          wl_registry_bind(registry, name, &xdg_toplevel_icon_manager_v1_interface, 1)
      );
    } else if (std::strcmp(interface, ext_foreign_toplevel_list_v1_interface.name) == 0) {
      state->extList = static_cast<ext_foreign_toplevel_list_v1*>(
          wl_registry_bind(registry, name, &ext_foreign_toplevel_list_v1_interface, 1)
      );
      ext_foreign_toplevel_list_v1_add_listener(state->extList, &kExtListListener, state);
    } else if (std::strcmp(interface, umbriel_toplevel_icon_manager_v1_interface.name) == 0) {
      state->umbrielIconManager = static_cast<umbriel_toplevel_icon_manager_v1*>(
          wl_registry_bind(registry, name, &umbriel_toplevel_icon_manager_v1_interface, 1)
      );
    }
  }
  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };

  bool waitUntil(wl_display* display, auto&& predicate) {
    for (int i = 0; i < 100; ++i) {
      if (predicate()) {
        return true;
      }
      if (wl_display_roundtrip(display) < 0) {
        return false;
      }
    }
    return predicate();
  }
} // namespace

int main() {
  State state{};
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "failed to connect to Wayland display");
    return EXIT_FAILURE;
  }

  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);

  if (state.compositor == nullptr
      || state.shm == nullptr
      || state.wmBase == nullptr
      || state.xdgIconManager == nullptr
      || state.extList == nullptr
      || state.umbrielIconManager == nullptr) {
    std::println(stderr, "missing required Wayland globals");
    return EXIT_FAILURE;
  }

  state.windowBuffer = createSolidBuffer(state.shm, 64, 64, 0xFF222222U);
  ShmBuffer icon1Buf = createSolidBuffer(state.shm, 4, 4, 0xFF112233U);
  ShmBuffer icon2Buf48 = createSolidBuffer(state.shm, 48, 48, 0xFF445566U);
  ShmBuffer icon2Buf32 = createSolidBuffer(state.shm, 32, 32, 0xFF778899U);
  if (state.windowBuffer.resource == nullptr
      || icon1Buf.resource == nullptr
      || icon2Buf48.resource == nullptr
      || icon2Buf32.resource == nullptr) {
    std::println(stderr, "failed to allocate shm buffers");
    return EXIT_FAILURE;
  }

  state.surface = wl_compositor_create_surface(state.compositor);
  state.xdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, state.surface);
  xdg_surface_add_listener(state.xdgSurface, &kXdgSurfaceListener, &state);
  state.toplevel = xdg_surface_get_toplevel(state.xdgSurface);
  xdg_toplevel_add_listener(state.toplevel, &kToplevelListener, &state);
  xdg_toplevel_set_app_id(state.toplevel, "toplevel-icon-test");
  xdg_toplevel_set_title(state.toplevel, "toplevel-icon-test");

  // 1. Set initial icon before initial commit (window stays configured but unmapped).
  xdg_toplevel_icon_v1* icon1 = xdg_toplevel_icon_manager_v1_create_icon(state.xdgIconManager);
  xdg_toplevel_icon_v1_set_name(icon1, "initial-icon");
  xdg_toplevel_icon_v1_add_buffer(icon1, icon1Buf.resource, 1);
  xdg_toplevel_icon_manager_v1_set_icon(state.xdgIconManager, state.toplevel, icon1);
  xdg_toplevel_icon_v1_destroy(icon1);

  wl_surface_commit(state.surface);
  if (!waitUntil(state.display, [&] { return state.configured && state.foreignReady; })) {
    std::println(stderr, "timed out waiting for foreign toplevel handle");
    return EXIT_FAILURE;
  }

  state.iconObserver =
      umbriel_toplevel_icon_manager_v1_get_toplevel_icon(state.umbrielIconManager, state.foreignHandle);
  umbriel_toplevel_icon_v1_add_listener(state.iconObserver, &kIconListener, &state);

  if (!waitUntil(state.display, [&] { return state.doneCount >= 1; })
      || state.committedName != "initial-icon"
      || state.committedWidth != 4
      || state.committedHeight != 4
      || state.committedScale != 1
      || state.committedFormat != DRM_FORMAT_ARGB8888) {
    std::println(
        stderr, "initial icon metadata mismatch: name='{}' {}x{}", state.committedName, state.committedWidth,
        state.committedHeight
    );
    return EXIT_FAILURE;
  }

  umbriel_toplevel_icon_v1_request_pixels(state.iconObserver);
  if (!waitUntil(state.display, [&] { return state.pixelsCount == 1; })
      || state.lastPixelsWidth != 4
      || state.lastPixelsHeight != 4
      || state.lastPixelsFormat != DRM_FORMAT_ARGB8888
      || state.lastPixel != 0xFF112233U) {
    std::println(stderr, "initial icon pixel mismatch: got {:#x}", state.lastPixel);
    return EXIT_FAILURE;
  }

  // 2. While still unmapped, stage a replacement icon (48x48 @1 and 32x32 @2) and request
  // fullscreen without committing. Neither set_icon nor the unmapped fullscreen request may
  // publish the pending icon before wl_surface.commit.
  xdg_toplevel_icon_v1* icon2 = xdg_toplevel_icon_manager_v1_create_icon(state.xdgIconManager);
  xdg_toplevel_icon_v1_set_name(icon2, "updated-icon");
  xdg_toplevel_icon_v1_add_buffer(icon2, icon2Buf32.resource, 2);
  xdg_toplevel_icon_v1_add_buffer(icon2, icon2Buf48.resource, 1);
  xdg_toplevel_icon_manager_v1_set_icon(state.xdgIconManager, state.toplevel, icon2);
  xdg_toplevel_icon_v1_destroy(icon2);
  xdg_toplevel_set_fullscreen(state.toplevel, nullptr);

  wl_display_roundtrip(state.display);
  if (state.doneCount != 1 || state.committedName != "initial-icon" || state.committedWidth != 4) {
    std::println(
        stderr, "icon update applied before wl_surface.commit: doneCount={} name='{}' {}x{}", state.doneCount,
        state.committedName, state.committedWidth, state.committedHeight
    );
    return EXIT_FAILURE;
  }

  // Map the window and commit the staged replacement icon.
  xdg_toplevel_unset_fullscreen(state.toplevel);
  wl_surface_attach(state.surface, state.windowBuffer.resource, 0, 0);
  wl_surface_commit(state.surface);
  if (!waitUntil(state.display, [&] { return state.doneCount >= 2; })
      || state.committedName != "updated-icon"
      || state.committedWidth != 48
      || state.committedHeight != 48
      || state.committedScale != 1) {
    std::println(
        stderr, "updated icon metadata mismatch: name='{}' {}x{} @{}", state.committedName, state.committedWidth,
        state.committedHeight, state.committedScale
    );
    return EXIT_FAILURE;
  }

  umbriel_toplevel_icon_v1_request_pixels(state.iconObserver);
  if (!waitUntil(state.display, [&] { return state.pixelsCount == 2; })
      || state.lastPixelsWidth != 48
      || state.lastPixelsHeight != 48
      || state.lastPixel != 0xFF445566U) {
    std::println(stderr, "updated icon pixel mismatch: got {:#x}", state.lastPixel);
    return EXIT_FAILURE;
  }

  // 3. Clear icon: must stay pending until commit, then deliver empty metadata + pixels_failed.
  xdg_toplevel_icon_manager_v1_set_icon(state.xdgIconManager, state.toplevel, nullptr);
  wl_display_roundtrip(state.display);
  if (state.doneCount != 2 || state.committedName != "updated-icon" || state.committedWidth != 48) {
    std::println(
        stderr, "icon clear applied before wl_surface.commit: doneCount={} name='{}' {}x{}", state.doneCount,
        state.committedName, state.committedWidth, state.committedHeight
    );
    return EXIT_FAILURE;
  }

  wl_surface_commit(state.surface);
  if (!waitUntil(state.display, [&] { return state.doneCount >= 3; })
      || !state.committedName.empty()
      || state.committedWidth != 0
      || state.committedHeight != 0) {
    std::println(
        stderr, "cleared icon metadata mismatch: name='{}' {}x{}", state.committedName, state.committedWidth,
        state.committedHeight
    );
    return EXIT_FAILURE;
  }

  umbriel_toplevel_icon_v1_request_pixels(state.iconObserver);
  if (!waitUntil(state.display, [&] { return state.pixelsFailedCount == 1; })) {
    std::println(stderr, "expected pixels_failed after icon clear");
    return EXIT_FAILURE;
  }

  // 4. Close the toplevel and verify closed event on the icon observer.
  xdg_toplevel_destroy(state.toplevel);
  xdg_surface_destroy(state.xdgSurface);
  wl_surface_destroy(state.surface);
  state.toplevel = nullptr;
  state.xdgSurface = nullptr;
  state.surface = nullptr;

  if (!waitUntil(state.display, [&] { return state.closed; })) {
    std::println(stderr, "expected closed event after window destruction");
    return EXIT_FAILURE;
  }

  umbriel_toplevel_icon_v1_destroy(state.iconObserver);
  ext_foreign_toplevel_handle_v1_destroy(state.foreignHandle);
  umbriel_toplevel_icon_manager_v1_destroy(state.umbrielIconManager);
  ext_foreign_toplevel_list_v1_destroy(state.extList);
  xdg_toplevel_icon_manager_v1_destroy(state.xdgIconManager);
  xdg_wm_base_destroy(state.wmBase);
  destroyBuffer(icon2Buf32);
  destroyBuffer(icon2Buf48);
  destroyBuffer(icon1Buf);
  destroyBuffer(state.windowBuffer);
  wl_shm_destroy(state.shm);
  wl_compositor_destroy(state.compositor);
  wl_registry_destroy(registry);
  wl_display_disconnect(state.display);
  std::println("toplevel-icon lifecycle verified: initial, update, clear, and close");
  return EXIT_SUCCESS;
}
