#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;
struct wlr_surface;
struct wlr_tablet;
struct wlr_tablet_v2_tablet;
struct wlr_tablet_v2_tablet_pad;

namespace umbriel {
  class Server;

  // Owns tablets and tablet pads: their libinput settings, the region each tablet maps to, which tablet each pad pairs
  // with, and pad enter/leave following keyboard focus. Construct after the seat exists.
  class TabletDevices {
  public:
    explicit TabletDevices(Server& server);
    ~TabletDevices();

    TabletDevices(const TabletDevices&) = delete;
    TabletDevices& operator=(const TabletDevices&) = delete;

    void addTablet(wlr_input_device* device);
    void addPad(wlr_input_device* device);
    void applyConfig();
    // Recompute the mapping for every tablet: focused window, focused output, named output, or full layout. Called at
    // the start of every tablet event so dynamic targets reflect current focus without signal hooks.
    void remap();
    // The tablet-v2 handle for a wlroots tablet, or nullptr when unknown.
    wlr_tablet_v2_tablet* v2From(const wlr_tablet* tablet) const;

  private:
    struct Tablet {
      TabletDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet* v2 = nullptr;
      wl_listener destroy{};
    };
    struct Pad {
      TabletDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wlr_tablet_v2_tablet_pad* v2 = nullptr;
      // The tablet this pad is paired with for enter/leave delivery; may be null.
      Tablet* tablet = nullptr;
      // Surface currently sent pad enter; the paired tablet's focused surface.
      wlr_surface* enteredSurface = nullptr;
      wl_listener destroy{};
      wl_listener button{};
      wl_listener ring{};
      wl_listener strip{};
    };

    void applyTabletConfig(Tablet& tablet);
    static void applyPadConfig(Pad& pad);
    void pairPads();
    static void onTabletDestroy(wl_listener* listener, void* data);
    static void onPadDestroy(wl_listener* listener, void* data);
    static void onPadButton(wl_listener* listener, void* data);
    static void onPadRing(wl_listener* listener, void* data);
    static void onPadStrip(wl_listener* listener, void* data);
    static void onKeyboardFocusChange(wl_listener* listener, void* data);

    Server& m_server;
    std::vector<std::unique_ptr<Tablet>> m_tablets;
    std::vector<std::unique_ptr<Pad>> m_pads;
    wl_listener m_keyboardFocusChange{};
  };

} // namespace umbriel
