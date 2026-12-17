// Maps an xdg toplevel whose whole visible content is drawn by a desynchronized wl_subsurface covering the parent
// surface exactly. The parent buffer is opaque red and the child opaque blue, so a screenshot tells which surface a
// pixel came from and whether the compositor rounded the subsurface to the window corner radius. Prints "mapped" once
// both surfaces are up, then stays connected until killed. The optional "animate" mode continually damages only the
// child. TRANSLUCENT_CONTENT gives the child premultiplied half-alpha magenta over a transparent parent. OPAQUE_CONTENT
// draws both surfaces in XRGB8888, so the child hides the parent and is the one buffer a fullscreen window shows.
// OFFSET_GEOMETRY=<px> places the child above and left of the parent and puts the window geometry origin there, so the
// main surface is inset and its corners are interior to the window; the child then sits below the parent.
// STALE_GEOMETRY declares the window geometry once, at the first size, while still redrawing both buffers at every
// configured size. A green square near the child's right edge reveals cropping or uneven scaling.
// FIXED_SIZE pins the toplevel's minimum and maximum size to the fallback dimensions, like the size
// hints Wine gives an X11 game window. HOLD_SIZE acknowledges configures while keeping the fallback dimensions.
// CHILD_ON_STDIN reads commands: `h` attaches a null buffer to the child, `d` also destroys its subsurface role while
// the surface lives on, and `s` maps it again, as a subsurface of the parent once more after `d`. `p` maps an empty
// green popup of the window, and after `d`, `m` makes the child a subsurface of that popup instead. Each prints
// child-hidden, child-detached, child-shown, popup-mapped or child-moved once applied.
// Usage: subsurface-client [title [width height [animate]]]. The dimensions are a fallback: a configure adopts it.

#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <print>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {

  struct Buffer {
    wl_buffer* resource = nullptr;
    void* pixels = MAP_FAILED;
    size_t size = 0;
  };

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_subcompositor* subcompositor = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wmBase = nullptr;
    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_toplevel* toplevel = nullptr;
    wl_surface* child = nullptr;
    wl_subsurface* subsurface = nullptr;
    wl_callback* childFrame = nullptr;
    Buffer parentBuffer;
    Buffer childBuffer;
    int width = 640;
    int height = 480;
    int presentedWidth = 0;
    int presentedHeight = 0;
    // Logical margin by which the child, and with it the window geometry origin, sits above and left of the parent.
    int offset = 0;
    bool mapped = false;
    bool animateChild = false;
    bool initialFullscreen = false;
    bool fixedSize = false;
    bool holdSize = false;
    bool fullscreenBeforeMap = false;
    bool transparentContent = false;
    bool translucentContent = false;
    bool opaqueContent = false;
    // Declare the window geometry once and never again, the way Electron acks a configure and redraws at the new size
    // while leaving set_window_geometry at the size it had before.
    bool staleGeometry = false;
    bool geometryDeclared = false;
    int geometryWidth = 0;
    int geometryHeight = 0;
    bool reportedFirstConfigure = false;
    bool childHidden = false;
    wl_surface* popup = nullptr;
    Buffer popupBuffer;
    bool popupConfigured = false;
  };

  void requestChildFrame(State& state);

  void childFrameDone(void* data, wl_callback* callback, uint32_t /*time*/) {
    auto& state = *static_cast<State*>(data);
    wl_callback_destroy(callback);
    state.childFrame = nullptr;
    if (!state.animateChild || state.child == nullptr || state.childHidden) {
      return;
    }
    requestChildFrame(state);
    wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
    wl_surface_commit(state.child);
  }

  constexpr wl_callback_listener kChildFrameListener = {
      .done = childFrameDone,
  };

  void requestChildFrame(State& state) {
    if (state.childFrame != nullptr) {
      return;
    }
    state.childFrame = wl_surface_frame(state.child);
    wl_callback_add_listener(state.childFrame, &kChildFrameListener, &state);
  }

  void destroyBuffer(Buffer& buffer) {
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

  Buffer createBuffer(State& state, int width, int height, uint32_t color) {
    Buffer buffer;
    const int stride = width * 4;
    buffer.size = static_cast<size_t>(stride) * static_cast<size_t>(height);
    const int fd = memfd_create("umbriel-subsurface-client", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(buffer.size)) < 0) {
      if (fd >= 0) {
        close(fd);
      }
      return buffer;
    }

    buffer.pixels = mmap(nullptr, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (buffer.pixels == MAP_FAILED) {
      close(fd);
      return buffer;
    }
    std::fill_n(static_cast<uint32_t*>(buffer.pixels), buffer.size / sizeof(uint32_t), color);

    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(buffer.size));
    const uint32_t format = state.opaqueContent ? WL_SHM_FORMAT_XRGB8888 : WL_SHM_FORMAT_ARGB8888;
    buffer.resource = wl_shm_pool_create_buffer(pool, 0, width, height, stride, format);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
  }

  // The child always carries a buffer of the current window size: the compositor's rounding is measured against the
  // window box, so a stale child size would move the corner the check samples. Re-attach only on an actual size
  // change; the previous buffers are released after the commit that replaces them.
  bool presentSize(State& state) {
    if (state.width == state.presentedWidth && state.height == state.presentedHeight) {
      // Nothing to redraw, but the acked configure still needs a commit to be applied.
      wl_surface_commit(state.surface);
      return true;
    }

    const uint32_t parentColor = state.transparentContent || state.translucentContent ? 0x00000000 : 0xFFFF0000;
    const uint32_t childColor = state.transparentContent ? 0x00000000
        : state.translucentContent                       ? 0x80800080
                                                         : 0xFF0000FF;
    // The child always covers the whole window box. In offset mode the parent gives up the margin the child occupies
    // above and left of it, so the two together still cover the box exactly once.
    const int parentWidth = std::max(1, state.width - state.offset);
    const int parentHeight = std::max(1, state.height - state.offset);
    Buffer parent = createBuffer(state, parentWidth, parentHeight, parentColor);
    Buffer child = createBuffer(state, state.width, state.height, childColor);
    if (parent.resource == nullptr || child.resource == nullptr) {
      destroyBuffer(parent);
      destroyBuffer(child);
      return false;
    }

    if (state.staleGeometry) {
      auto* pixels = static_cast<uint32_t*>(child.pixels);
      const int side = std::min({100, state.width / 2, state.height / 2});
      const int left = state.width - 2 * side;
      const int top = (state.height - side) / 2;
      for (int y = top; y < top + side; ++y) {
        std::fill_n(pixels + y * state.width + left, side, 0xFF00FF00U);
      }
    }

    if (!state.childHidden) {
      wl_surface_attach(state.child, child.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      if (state.animateChild) {
        requestChildFrame(state);
      }
      wl_surface_commit(state.child);
    }

    if (state.staleGeometry) {
      if (!state.geometryDeclared) {
        state.geometryWidth = state.width;
        state.geometryHeight = state.height;
        xdg_surface_set_window_geometry(state.xdgSurface, 0, 0, state.geometryWidth, state.geometryHeight);
        state.geometryDeclared = true;
      }
      std::println("drew {}x{} geometry {}x{}", state.width, state.height, state.geometryWidth, state.geometryHeight);
      std::fflush(stdout);
    } else if (state.offset > 0) {
      // The window box starts at the child's top-left, which is outside the parent surface.
      xdg_surface_set_window_geometry(state.xdgSurface, -state.offset, -state.offset, state.width, state.height);
    }
    wl_surface_attach(state.surface, parent.resource, 0, 0);
    wl_surface_damage_buffer(state.surface, 0, 0, parentWidth, parentHeight);
    wl_surface_commit(state.surface);

    destroyBuffer(state.parentBuffer);
    destroyBuffer(state.childBuffer);
    state.parentBuffer = parent;
    state.childBuffer = child;
    state.presentedWidth = state.width;
    state.presentedHeight = state.height;
    return true;
  }

  void xdgSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    auto& state = *static_cast<State*>(data);
    xdg_surface_ack_configure(xdgSurface, serial);
    if (state.fullscreenBeforeMap && !state.mapped) {
      // Some game bridges request fullscreen after acknowledging the initial windowed configure, then attach their
      // first buffer before the compositor's fullscreen configure arrives. Keep the request and map commit ordered in
      // the same client batch so the harness exercises that pending-state window.
      xdg_toplevel_set_fullscreen(state.toplevel, nullptr);
      state.fullscreenBeforeMap = false;
    }
    if (!presentSize(state)) {
      std::println(stderr, "subsurface-client: failed to allocate shared-memory buffers");
      return;
    }
    if (!state.mapped) {
      state.mapped = true;
      std::println("mapped");
      std::fflush(stdout);
    }
  }

  constexpr xdg_surface_listener kXdgSurfaceListener = {
      .configure = xdgSurfaceConfigure,
  };

  void popupSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    xdg_surface_ack_configure(xdgSurface, serial);
    static_cast<State*>(data)->popupConfigured = true;
  }

  constexpr xdg_surface_listener kPopupSurfaceListener = {
      .configure = popupSurfaceConfigure,
  };

  void popupConfigure(void*, xdg_popup*, int32_t, int32_t, int32_t, int32_t) {}
  void popupDone(void*, xdg_popup*) {}

  constexpr xdg_popup_listener kPopupListener = {
      .configure = popupConfigure,
      .popup_done = popupDone,
      .repositioned = nullptr,
  };

  // Maps an empty green popup of the window, a parent outside the window's own surface tree.
  void mapPopup(State& state) {
    const int width = std::max(1, state.width / 2);
    const int height = std::max(1, state.height / 2);
    state.popup = wl_compositor_create_surface(state.compositor);
    xdg_surface* popupXdg = xdg_wm_base_get_xdg_surface(state.wmBase, state.popup);
    xdg_surface_add_listener(popupXdg, &kPopupSurfaceListener, &state);
    xdg_positioner* positioner = xdg_wm_base_create_positioner(state.wmBase);
    xdg_positioner_set_size(positioner, width, height);
    xdg_positioner_set_anchor_rect(positioner, 0, 0, state.width, state.height);
    xdg_popup* popup = xdg_surface_get_popup(popupXdg, state.xdgSurface, positioner);
    xdg_popup_add_listener(popup, &kPopupListener, &state);
    xdg_positioner_destroy(positioner);
    wl_surface_commit(state.popup);
    while (!state.popupConfigured && wl_display_roundtrip(state.display) >= 0) {
    }
    state.popupBuffer = createBuffer(state, width, height, 0xFF00FF00);
    wl_surface_attach(state.popup, state.popupBuffer.resource, 0, 0);
    wl_surface_damage_buffer(state.popup, 0, 0, width, height);
    wl_surface_commit(state.popup);
  }

  void moveChildToPopup(State& state) {
    state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.popup);
    wl_subsurface_set_desync(state.subsurface);
    wl_surface_attach(state.child, state.childBuffer.resource, 0, 0);
    wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
    wl_surface_commit(state.child);
    wl_surface_commit(state.popup);
  }

  void toplevelConfigure(void* data, xdg_toplevel*, int32_t width, int32_t height, wl_array* states) {
    auto& state = *static_cast<State*>(data);
    bool fullscreen = false;
    auto* value = static_cast<uint32_t*>(states->data);
    auto* end = value + states->size / sizeof(*value);
    for (; value != end; ++value) {
      if (*value == XDG_TOPLEVEL_STATE_FULLSCREEN) {
        fullscreen = true;
      }
    }
    if (!state.reportedFirstConfigure) {
      std::println("first-configure {} {} {}", width, height, fullscreen ? "fullscreen" : "windowed");
      std::fflush(stdout);
      state.reportedFirstConfigure = true;
    }
    if (width > 0 && !state.holdSize) {
      state.width = width;
    }
    if (height > 0 && !state.holdSize) {
      state.height = height;
    }
  }

  void toplevelClose(void*, xdg_toplevel*) {}

  constexpr xdg_toplevel_listener kToplevelListener = {
      .configure = toplevelConfigure,
      .close = toplevelClose,
      .configure_bounds = nullptr,
      .wm_capabilities = nullptr,
  };

  void wmBasePing(void*, xdg_wm_base* wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }

  constexpr xdg_wm_base_listener kWmBaseListener = {
      .ping = wmBasePing,
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0) {
      state.subcompositor =
          static_cast<wl_subcompositor*>(wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      state.wmBase =
          static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 1U)));
      xdg_wm_base_add_listener(state.wmBase, &kWmBaseListener, &state);
    }
  }

  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };

} // namespace

int main(int argc, char** argv) {
  State state;
  state.initialFullscreen = std::getenv("INITIAL_FULLSCREEN") != nullptr;
  state.fixedSize = std::getenv("FIXED_SIZE") != nullptr;
  state.holdSize = std::getenv("HOLD_SIZE") != nullptr;
  state.fullscreenBeforeMap = std::getenv("FULLSCREEN_BEFORE_MAP") != nullptr;
  state.transparentContent = std::getenv("TRANSPARENT_CONTENT") != nullptr;
  state.translucentContent = std::getenv("TRANSLUCENT_CONTENT") != nullptr;
  state.opaqueContent = std::getenv("OPAQUE_CONTENT") != nullptr;
  state.staleGeometry = std::getenv("STALE_GEOMETRY") != nullptr;
  if (const char* offset = std::getenv("OFFSET_GEOMETRY")) {
    state.offset = std::max(0, std::stoi(offset));
  }
  if (argc > 2) {
    state.width = std::max(1, std::stoi(argv[2]));
  }
  if (argc > 3) {
    state.height = std::max(1, std::stoi(argv[3]));
  }
  state.animateChild = argc > 4 && std::strcmp(argv[4], "animate") == 0;
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "subsurface-client: cannot connect to WAYLAND_DISPLAY");
    return EXIT_FAILURE;
  }

  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);
  wl_display_roundtrip(state.display);

  if (state.compositor == nullptr
      || state.subcompositor == nullptr
      || state.shm == nullptr
      || state.wmBase == nullptr) {
    std::println(stderr, "subsurface-client: compositor is missing a required Wayland global");
    return EXIT_FAILURE;
  }

  const char* title = argc > 1 ? argv[1] : "subsurface-client";
  state.surface = wl_compositor_create_surface(state.compositor);
  state.xdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, state.surface);
  xdg_surface_add_listener(state.xdgSurface, &kXdgSurfaceListener, &state);
  state.toplevel = xdg_surface_get_toplevel(state.xdgSurface);
  xdg_toplevel_add_listener(state.toplevel, &kToplevelListener, &state);
  xdg_toplevel_set_title(state.toplevel, title);
  xdg_toplevel_set_app_id(state.toplevel, title);

  // Desynchronized, like Firefox: the child commits its own content without waiting for a parent commit.
  state.child = wl_compositor_create_surface(state.compositor);
  state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.surface);
  wl_subsurface_set_position(state.subsurface, -state.offset, -state.offset);
  if (state.offset > 0) {
    // The parent has to stay visible: it is the surface whose own corners must not round in offset mode.
    wl_subsurface_place_below(state.subsurface, state.surface);
  }
  wl_subsurface_set_desync(state.subsurface);

  if (state.fixedSize) {
    xdg_toplevel_set_min_size(state.toplevel, state.width, state.height);
    xdg_toplevel_set_max_size(state.toplevel, state.width, state.height);
  }
  if (state.initialFullscreen) {
    // A game window that is already output-sized asks for fullscreen before its first buffer.
    xdg_toplevel_set_fullscreen(state.toplevel, nullptr);
  }
  wl_surface_commit(state.surface);

  const bool controlled = std::getenv("CHILD_ON_STDIN") != nullptr;
  while (true) {
    if (!controlled) {
      if (wl_display_dispatch(state.display) < 0) {
        break;
      }
      continue;
    }
    if (wl_display_dispatch_pending(state.display) < 0 || wl_display_flush(state.display) < 0) {
      break;
    }
    pollfd fds[] = {{wl_display_get_fd(state.display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    if (poll(fds, 2, -1) < 0) {
      break;
    }
    if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && wl_display_dispatch(state.display) < 0) {
      break;
    }
    if ((fds[1].revents & POLLIN) == 0) {
      if ((fds[1].revents & POLLHUP) != 0) {
        break;
      }
      continue;
    }
    char command = 0;
    if (read(STDIN_FILENO, &command, 1) != 1) {
      break;
    }
    const char* reply = nullptr;
    if (command == 'h' || command == 'd') {
      state.childHidden = true;
      wl_surface_attach(state.child, nullptr, 0, 0);
      wl_surface_commit(state.child);
      if (command == 'd') {
        // The surface outlives its subsurface role.
        wl_subsurface_destroy(state.subsurface);
        state.subsurface = nullptr;
      }
      reply = command == 'h' ? "child-hidden" : "child-detached";
    } else if (command == 's') {
      state.childHidden = false;
      const bool reattach = state.subsurface == nullptr;
      if (reattach) {
        state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.surface);
        wl_subsurface_set_position(state.subsurface, -state.offset, -state.offset);
        wl_subsurface_set_desync(state.subsurface);
      }
      wl_surface_attach(state.child, state.childBuffer.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      if (state.animateChild) {
        requestChildFrame(state);
      }
      wl_surface_commit(state.child);
      if (reattach) {
        // A new subsurface joins its parent's stack on the parent's next commit.
        wl_surface_commit(state.surface);
      }
      reply = "child-shown";
    } else if (command == 'p' && state.popup == nullptr) {
      mapPopup(state);
      reply = "popup-mapped";
    } else if (command == 'm' && state.subsurface == nullptr && state.popup != nullptr) {
      state.childHidden = false;
      moveChildToPopup(state);
      reply = "child-moved";
    } else {
      continue;
    }
    wl_display_roundtrip(state.display);
    std::println("{}", reply);
    std::fflush(stdout);
  }

  if (state.childFrame != nullptr) {
    wl_callback_destroy(state.childFrame);
  }
  if (state.subsurface != nullptr) {
    wl_subsurface_destroy(state.subsurface);
  }
  if (state.child != nullptr) {
    wl_surface_destroy(state.child);
  }
  if (state.toplevel != nullptr) {
    xdg_toplevel_destroy(state.toplevel);
  }
  if (state.xdgSurface != nullptr) {
    xdg_surface_destroy(state.xdgSurface);
  }
  if (state.surface != nullptr) {
    wl_surface_destroy(state.surface);
  }
  destroyBuffer(state.childBuffer);
  destroyBuffer(state.parentBuffer);
  destroyBuffer(state.popupBuffer);
  wl_display_disconnect(state.display);
  return EXIT_SUCCESS;
}
