#pragma once

#include "input/client_cursor.h"

#include <cstdint>
#include <functional>
#include <string>

struct wl_event_loop;
struct wl_event_source;
struct wlr_cursor;
struct wlr_surface;
struct wlr_xcursor_manager;

namespace umbriel {

  class SeatFocus;

  // What the cursor looks like: the theme, whether the compositor or the focused client chooses the image, and hiding
  // it while it is idle or the user types.
  class CursorImage {
  public:
    struct Hooks {
      // visible() changed.
      std::function<void()> visibilityChanged;
      // The image was handed back or shown again: the client under the pointer may not know where the pointer is.
      std::function<void()> restored;
      // A new theme was loaded. The previous manager's images are gone once this returns.
      std::function<void(wlr_xcursor_manager*)> themeChanged;
      // Whether a surface belongs to the X server, whose cursors are matched against the theme.
      std::function<bool(const wlr_surface*)> fromXwayland;
    };

    CursorImage(wlr_cursor* cursor, wl_event_loop* loop, const SeatFocus& seat, Hooks hooks);
    ~CursorImage();

    CursorImage(const CursorImage&) = delete;
    CursorImage& operator=(const CursorImage&) = delete;

    ClientCursor& client() { return m_client; }
    const ClientCursor& client() const { return m_client; }
    wlr_xcursor_manager* theme() const { return m_theme; }
    void applyConfig();

    bool visible() const { return !m_hidden; }
    // The pointer was used: shows the cursor and restarts the idle timer.
    void show();
    // The user typed, which hides the cursor when so configured.
    void noteTyping();
    // Stays hidden until show(). Does nothing while a client has a button held.
    void hide();

    // Shows a surface as the cursor unless the cursor is hidden; null shows none.
    void setSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY);
    // An empty name shows none, for the picker that draws its own.
    void setNamed(const char* name);
    // Shows a cursor of the compositor's own; null hands it back to the client.
    void setOverride(const char* name);
    bool overridden() const { return m_overridden; }
    // Shows the default cursor where no client has a say, unless the compositor shows its own.
    void setDefault();

  private:
    void reveal();
    void restoreClient();
    void updateHideTimer();
    static int onHideTimer(void* data);

    wlr_cursor* m_cursor;
    wl_event_loop* m_loop;
    const SeatFocus& m_seat;
    Hooks m_hooks;
    wlr_xcursor_manager* m_theme = nullptr;
    std::string m_themeName;
    int m_themeSize = 0;
    // The manager and name behind the image on screen; null for a client surface.
    wlr_xcursor_manager* m_shownTheme = nullptr;
    std::string m_shownName;
    bool m_overridden = false;
    std::string m_overrideName;
    bool m_hidden = false;
    wl_event_source* m_hideTimer = nullptr;
    ClientCursor m_client;
  };

} // namespace umbriel
