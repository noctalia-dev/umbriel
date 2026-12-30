// One client with any number of layer surfaces that carry umbriel_shell_material_v1 objects, driven by stdin. Every
// surface starts with a transparent buffer, so only the backing the compositor draws for it is visible.
//
//   surface NAME OUTPUT LAYER ANCHORS TOP LEFT WIDTH HEIGHT  maps a layer surface. LAYER and ANCHORS are the protocol's
//                                                            numbers; size 0 spans the output between opposite anchors.
//   popup NAME PARENT X Y WIDTH HEIGHT    maps an xdg_popup of a layer surface.
//   REQUEST NAME ARGUMENT...              sends the material request of that name, such as `set_bar bar 0 0 0 100 40
//   ...`.
//                                         Fixed-point arguments are decimals, colors RRGGBBAA. set_panel takes the name
//                                         of its host first. The first request creates the material object.
//   release NAME                          destroys the material object.
//   color NAME AARRGGBB                   attaches a buffer of that premultiplied color.
//   commit NAME, unmap NAME, destroy NAME
//   sync LABEL                            prints `done LABEL` once the compositor has handled everything before it.

#include "umbriel-shell-material-v1-client-protocol.h"

#include <wayland-client.h>

#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {
  struct Output {
    wl_output* resource = nullptr;
    std::string name;
  };

  struct Globals {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    zwlr_layer_shell_v1* layerShell = nullptr;
    xdg_wm_base* wmBase = nullptr;
    umbriel_shell_material_manager_v1* materials = nullptr;
    std::vector<std::unique_ptr<Output>> outputs;
  };

  struct Surface {
    Globals* globals = nullptr;
    wl_surface* surface = nullptr;
    zwlr_layer_surface_v1* layer = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_popup* popup = nullptr;
    umbriel_shell_material_v1* material = nullptr;
    int width = 0;
    int height = 0;
    bool configured = false;
  };

  [[noreturn]] void fail(std::string_view message) {
    std::println(stderr, "shell-material-client: {}", message);
    std::exit(EXIT_FAILURE);
  }

  void attach(Surface& target, uint32_t color) {
    const int stride = target.width * 4;
    const auto size = static_cast<size_t>(stride) * static_cast<size_t>(target.height);
    const int fd = memfd_create("umbriel-shell-material-client", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) < 0) {
      fail("cannot allocate a buffer");
    }
    void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
      fail("cannot map a buffer");
    }
    std::fill_n(static_cast<uint32_t*>(pixels), size / sizeof(uint32_t), color);
    munmap(pixels, size);
    wl_shm_pool* pool = wl_shm_create_pool(target.globals->shm, fd, static_cast<int>(size));
    wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, target.width, target.height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    // The surface keeps the storage of a destroyed wl_buffer that was already committed.
    wl_surface_attach(target.surface, buffer, 0, 0);
    wl_surface_damage_buffer(target.surface, 0, 0, target.width, target.height);
    wl_surface_commit(target.surface);
    wl_display_roundtrip(target.globals->display);
    wl_buffer_destroy(buffer);
  }

  void layerConfigure(void* data, zwlr_layer_surface_v1* layer, uint32_t serial, uint32_t width, uint32_t height) {
    auto& self = *static_cast<Surface*>(data);
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    self.width = std::max(1, static_cast<int>(width));
    self.height = std::max(1, static_cast<int>(height));
    self.configured = true;
  }
  void layerClosed(void*, zwlr_layer_surface_v1*) {}
  constexpr zwlr_layer_surface_v1_listener kLayerListener{.configure = layerConfigure, .closed = layerClosed};

  void popupConfigure(void* data, xdg_popup*, int32_t, int32_t, int32_t width, int32_t height) {
    auto& self = *static_cast<Surface*>(data);
    self.width = width;
    self.height = height;
  }
  void popupDone(void*, xdg_popup*) {}
  void popupRepositioned(void*, xdg_popup*, uint32_t) {}
  constexpr xdg_popup_listener kPopupListener{
      .configure = popupConfigure, .popup_done = popupDone, .repositioned = popupRepositioned
  };

  void xdgConfigure(void* data, xdg_surface* surface, uint32_t serial) {
    xdg_surface_ack_configure(surface, serial);
    static_cast<Surface*>(data)->configured = true;
  }
  constexpr xdg_surface_listener kXdgSurfaceListener{.configure = xdgConfigure};

  void ping(void*, xdg_wm_base* base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
  constexpr xdg_wm_base_listener kWmBaseListener{.ping = ping};

  void
  outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
  void outputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
  void outputDone(void*, wl_output*) {}
  void outputScale(void*, wl_output*, int32_t) {}
  void outputName(void* data, wl_output*, const char* name) { static_cast<Output*>(data)->name = name; }
  void outputDescription(void*, wl_output*, const char*) {}
  constexpr wl_output_listener kOutputListener{
      .geometry = outputGeometry,
      .mode = outputMode,
      .done = outputDone,
      .scale = outputScale,
      .name = outputName,
      .description = outputDescription,
  };

  void global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
    auto& globals = *static_cast<Globals*>(data);
    const std::string_view offered = interface;
    const auto bind = [&]<typename T>(T*& target, const wl_interface& wanted, uint32_t version) {
      if (offered == wanted.name) {
        target = static_cast<T*>(wl_registry_bind(registry, name, &wanted, version));
      }
    };
    bind(globals.compositor, wl_compositor_interface, 4);
    bind(globals.shm, wl_shm_interface, 1);
    bind(globals.layerShell, zwlr_layer_shell_v1_interface, 4);
    bind(globals.wmBase, xdg_wm_base_interface, 1);
    bind(globals.materials, umbriel_shell_material_manager_v1_interface, 3);
    if (offered == wl_output_interface.name) {
      auto& output = *globals.outputs.emplace_back(std::make_unique<Output>());
      bind(output.resource, wl_output_interface, 4);
      wl_output_add_listener(output.resource, &kOutputListener, &output);
    }
  }
  void globalRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener{.global = global, .global_remove = globalRemove};

  class Arguments {
  public:
    explicit Arguments(std::istream& stream) : m_stream(stream) {}

    template <typename T> T next() {
      T value{};
      if (!(m_stream >> value)) {
        fail("missing or malformed argument");
      }
      return value;
    }
    wl_fixed_t fixed() { return wl_fixed_from_double(next<double>()); }
    uint32_t color() { return static_cast<uint32_t>(std::stoul(next<std::string>(), nullptr, 16)); }

  private:
    std::istream& m_stream;
  };

  void awaitConfigure(Surface& target) {
    wl_surface_commit(target.surface);
    while (!target.configured) {
      if (wl_display_dispatch(target.globals->display) < 0) {
        fail("disconnected before the configure");
      }
    }
    attach(target, 0);
  }

  using Surfaces = std::map<std::string, Surface, std::less<>>;

  Surface& create(Globals& globals, Surfaces& surfaces, const std::string& name) {
    Surface& target = surfaces[name];
    if (target.surface != nullptr) {
      fail("surface exists: " + name);
    }
    target.globals = &globals;
    target.surface = wl_compositor_create_surface(globals.compositor);
    return target;
  }

  void createLayer(Globals& globals, Surface& target, Arguments& args) {
    const auto outputName = args.next<std::string>();
    const auto output = std::ranges::find_if(globals.outputs, [&](const auto& o) { return o->name == outputName; });
    if (output == globals.outputs.end()) {
      fail("no output " + outputName);
    }
    const auto layer = args.next<uint32_t>();
    const auto anchors = args.next<uint32_t>();
    const auto top = args.next<int>();
    const auto left = args.next<int>();
    const auto width = args.next<uint32_t>();
    const auto height = args.next<uint32_t>();
    target.layer = zwlr_layer_shell_v1_get_layer_surface(
        globals.layerShell, target.surface, (*output)->resource, layer, "shell-material"
    );
    zwlr_layer_surface_v1_add_listener(target.layer, &kLayerListener, &target);
    zwlr_layer_surface_v1_set_exclusive_zone(target.layer, -1);
    zwlr_layer_surface_v1_set_anchor(target.layer, anchors);
    zwlr_layer_surface_v1_set_margin(target.layer, top, 0, 0, left);
    zwlr_layer_surface_v1_set_size(target.layer, width, height);
    awaitConfigure(target);
  }

  void createPopup(Globals& globals, Surface& target, const Surface& parent, Arguments& args) {
    xdg_positioner* positioner = xdg_wm_base_create_positioner(globals.wmBase);
    const int x = args.next<int>();
    const int y = args.next<int>();
    const int width = args.next<int>();
    const int height = args.next<int>();
    xdg_positioner_set_anchor_rect(positioner, x, y, 1, 1);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    xdg_positioner_set_size(positioner, width, height);
    target.xdgSurface = xdg_wm_base_get_xdg_surface(globals.wmBase, target.surface);
    xdg_surface_add_listener(target.xdgSurface, &kXdgSurfaceListener, &target);
    target.popup = xdg_surface_get_popup(target.xdgSurface, nullptr, positioner);
    xdg_popup_add_listener(target.popup, &kPopupListener, &target);
    zwlr_layer_surface_v1_get_popup(parent.layer, target.popup);
    xdg_positioner_destroy(positioner);
    awaitConfigure(target);
  }

  // Requests are sent as given: range checks belong to the compositor.
  bool sendRequest(std::string_view request, Surface& target, const Surfaces& surfaces, Arguments& args) {
    if (!request.starts_with("set_") && request != "clear") {
      return false;
    }
    if (target.material == nullptr) {
      target.material = umbriel_shell_material_manager_v1_get_material(target.globals->materials, target.surface);
    }
    auto* material = target.material;
    const auto fixed = [&] { return args.fixed(); };
    if (request == "clear") {
      umbriel_shell_material_v1_clear(material);
    } else if (request == "set_bar" || request == "set_bar_body") {
      const int edge = args.next<int>();
      const wl_fixed_t x = fixed(), y = fixed(), width = fixed(), height = fixed();
      const wl_fixed_t tl = fixed(), tr = fixed(), br = fixed(), bl = fixed();
      const bool body = request == "set_bar_body";
      const wl_fixed_t frame = body ? 0 : fixed();
      const uint32_t concave = body ? args.next<uint32_t>() : 0;
      const uint32_t tint = args.color(), border = args.color();
      const wl_fixed_t borderWidth = fixed(), shadow = fixed();
      const auto blur = args.next<uint32_t>();
      if (body) {
        umbriel_shell_material_v1_set_bar_body(
            material, edge, x, y, width, height, tl, tr, br, bl, concave, tint, border, borderWidth, shadow, blur
        );
      } else {
        umbriel_shell_material_v1_set_bar(
            material, edge, x, y, width, height, tl, tr, br, bl, frame, tint, border, borderWidth, shadow, blur
        );
      }
    } else if (request == "set_panel") {
      const auto host = surfaces.find(args.next<std::string>());
      if (host == surfaces.end()) {
        fail("unknown host");
      }
      const wl_fixed_t x = fixed(), y = fixed(), width = fixed(), height = fixed(), radius = fixed(), depth = fixed();
      umbriel_shell_material_v1_set_panel(material, host->second.surface, x, y, width, height, radius, depth);
    } else if (request == "set_detached") {
      const int edge = args.next<int>();
      const wl_fixed_t x = fixed(), y = fixed(), width = fixed(), height = fixed(), radius = fixed();
      const uint32_t tint = args.color(), border = args.color();
      const wl_fixed_t borderWidth = fixed(), shadow = fixed();
      const auto blur = args.next<uint32_t>();
      umbriel_shell_material_v1_set_detached(
          material, edge, x, y, width, height, radius, tint, border, borderWidth, shadow, blur, fixed()
      );
    } else if (request == "set_frame") {
      const wl_fixed_t thickness = fixed(), radius = fixed();
      const uint32_t tint = args.color(), border = args.color();
      const wl_fixed_t borderWidth = fixed(), shadow = fixed();
      umbriel_shell_material_v1_set_frame(
          material, thickness, radius, tint, border, borderWidth, shadow, args.next<uint32_t>()
      );
    } else if (request == "set_popup_shadow") {
      const wl_fixed_t radius = fixed();
      umbriel_shell_material_v1_set_popup_shadow(material, radius, fixed());
    } else if (request == "set_alpha_blur") {
      umbriel_shell_material_v1_set_alpha_blur(material);
    } else {
      return false;
    }
    return true;
  }

  void release(Surface& target) {
    if (target.material != nullptr) {
      umbriel_shell_material_v1_destroy(target.material);
      target.material = nullptr;
    }
  }

  void destroy(Surface& target) {
    if (target.popup != nullptr) {
      xdg_popup_destroy(target.popup);
      xdg_surface_destroy(target.xdgSurface);
    }
    if (target.layer != nullptr) {
      zwlr_layer_surface_v1_destroy(target.layer);
    }
    wl_surface_destroy(target.surface);
    // The material object outlives its surface here on purpose: the compositor must tolerate that order.
    release(target);
  }

  void run(Globals& globals, Surfaces& surfaces, const std::string& line) {
    std::istringstream stream(line);
    std::string action, name;
    if (!(stream >> action >> name)) {
      return;
    }
    Arguments args(stream);
    if (action == "sync") {
      if (wl_display_roundtrip(globals.display) < 0) {
        fail("the compositor closed the connection");
      }
      std::println("done {}", name);
      return;
    }
    if (action == "surface") {
      createLayer(globals, create(globals, surfaces, name), args);
      return;
    }
    if (action == "popup") {
      const auto parent = surfaces.find(args.next<std::string>());
      if (parent == surfaces.end()) {
        fail("unknown parent");
      }
      createPopup(globals, create(globals, surfaces, name), parent->second, args);
      return;
    }
    const auto found = surfaces.find(name);
    if (found == surfaces.end()) {
      fail("unknown surface " + name);
    }
    Surface& target = found->second;
    if (action == "commit") {
      wl_surface_commit(target.surface);
    } else if (action == "color") {
      attach(target, args.color());
    } else if (action == "unmap") {
      wl_surface_attach(target.surface, nullptr, 0, 0);
      wl_surface_commit(target.surface);
    } else if (action == "release") {
      release(target);
    } else if (action == "destroy") {
      destroy(target);
      surfaces.erase(found);
    } else if (!sendRequest(action, target, surfaces, args)) {
      fail("unknown command " + action);
    }
  }
} // namespace

int main() {
  // Checks tail this log while the client keeps running, so a full stdio buffer would hide events until exit.
  setvbuf(stdout, nullptr, _IOLBF, 0);
  Globals globals;
  globals.display = wl_display_connect(nullptr);
  if (globals.display == nullptr) {
    fail("cannot connect to WAYLAND_DISPLAY");
  }
  wl_registry_add_listener(wl_display_get_registry(globals.display), &kRegistryListener, &globals);
  wl_display_roundtrip(globals.display);
  wl_display_roundtrip(globals.display);
  if (globals.compositor == nullptr
      || globals.shm == nullptr
      || globals.layerShell == nullptr
      || globals.wmBase == nullptr
      || globals.materials == nullptr) {
    fail("missing protocol");
  }
  xdg_wm_base_add_listener(globals.wmBase, &kWmBaseListener, nullptr);
  Surfaces surfaces;
  for (std::string line; std::getline(std::cin, line);) {
    run(globals, surfaces, line);
  }
  wl_display_disconnect(globals.display);
  return EXIT_SUCCESS;
}
