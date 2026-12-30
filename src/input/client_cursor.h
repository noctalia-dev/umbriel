#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>

struct wlr_buffer;
struct wlr_surface;

namespace umbriel {

  class CursorImage;

  // What the focused client last asked the cursor to be, replayed when a compositor override ends. Wayland scopes a
  // cursor to the pointer focus, so this is forgotten when focus moves to another client.
  class ClientCursor {
  public:
    // `fromXwayland` tells whether a surface belongs to the X server.
    ClientCursor(CursorImage& image, std::function<bool(const wlr_surface*)> fromXwayland);
    ~ClientCursor();

    ClientCursor(const ClientCursor&) = delete;
    ClientCursor& operator=(const ClientCursor&) = delete;

    // A null `surface` hides the cursor. An Xwayland cursor whose image the theme has is shown by name instead.
    void setSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY, wl_client* owner);
    void setShape(const char* name, wl_client* owner);
    void pointerFocusChanged(wlr_surface* newSurface);
    // Shows the request, or the default cursor without one.
    void apply();

    bool xwaylandSurface() const { return m_fromXwayland && m_surface != nullptr; }
    // The cursor-shape name, or the theme cursor an Xwayland image matched. Empty for a raw surface.
    const std::string& shape() const { return m_shape; }
    // Looks an Xwayland image up again after the theme changed.
    void rematch();
    // Completes the surface's frame callback while wlroots does not present it.
    void finishFrame() const;
#ifdef UMBRIEL_HARNESS
    std::string_view sourceForTest() const;
#endif

  private:
    static void onOwnerDestroy(wl_listener* listener, void* data);
    static void onSurfaceDestroy(wl_listener* listener, void* data);
    static void onClientCommit(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    void handleCommit();
    void captureImage(wlr_buffer* buffer);
    std::optional<std::string> match() const;
    void forget();

    CursorImage& m_image;
    std::function<bool(const wlr_surface*)> m_isXwayland;
    bool m_known = false;
    wl_client* m_owner = nullptr;
    // Set for a client cursor surface, empty for a cursor-shape name. A known
    // client cursor with neither is the client hiding the cursor.
    wlr_surface* m_surface = nullptr;
    int32_t m_hotspotX = 0;
    int32_t m_hotspotY = 0;
    std::string m_shape;
    bool m_fromXwayland = false;
    // The Xwayland surface's image, for matching against the theme.
    std::vector<uint8_t> m_pixels;
    uint32_t m_imageWidth = 0;
    uint32_t m_imageHeight = 0;
    wl_listener m_ownerDestroy{};
    wl_listener m_surfaceDestroy{};
    wl_listener m_clientCommit{};
    wl_listener m_commit{};
  };

} // namespace umbriel
