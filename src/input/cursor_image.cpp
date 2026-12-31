#include "input/cursor_image.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  CursorImage::CursorImage(wlr_cursor* cursor, wl_event_loop* loop, const SeatFocus& seat, Hooks hooks)
      : m_cursor(cursor), m_loop(loop), m_seat(seat), m_hooks(std::move(hooks)), m_client(*this, m_hooks.fromXwayland) {
    const InputConfig::Cursor& configured = config().input.cursor;
    m_themeName = configured.theme;
    m_themeSize = configured.size;
    m_theme = wlr_xcursor_manager_create(m_themeName.empty() ? nullptr : m_themeName.c_str(), m_themeSize);
    updateHideTimer();
  }

  CursorImage::~CursorImage() {
    if (m_hideTimer != nullptr) {
      wl_event_source_remove(m_hideTimer);
    }
    // The image on screen can be the theme's.
    wlr_cursor_unset_image(m_cursor);
    wlr_xcursor_manager_destroy(m_theme);
  }

  void CursorImage::applyConfig() {
    const InputConfig::Cursor& configured = config().input.cursor;
    updateHideTimer();
    if (configured.theme == m_themeName && configured.size == m_themeSize) {
      return;
    }

    wlr_xcursor_manager* theme =
        wlr_xcursor_manager_create(configured.theme.empty() ? nullptr : configured.theme.c_str(), configured.size);
    if (theme == nullptr) {
      return;
    }

    wlr_xcursor_manager* previous = std::exchange(m_theme, theme);
    m_themeName = configured.theme;
    m_themeSize = configured.size;

    const bool xwaylandCursor = m_client.xwaylandSurface();
    if (xwaylandCursor) {
      m_client.rematch();
    }

    if (m_overridden) {
      setNamed(m_overrideName.c_str());
    } else if (xwaylandCursor) {
      m_client.apply();
    } else if (m_shownTheme == previous) {
      setNamed(m_shownName.c_str());
    } else if (m_seat.seat()->pointer_state.focused_surface == nullptr) {
      setNamed("default");
    }
    if (xwaylandCursor && !m_client.shape().empty()) {
      m_client.finishFrame();
    }
    if (m_hooks.themeChanged) {
      m_hooks.themeChanged(theme);
    }
    wlr_xcursor_manager_destroy(previous);
  }

  void CursorImage::reveal() {
    if (!m_hidden) {
      return;
    }
    m_hidden = false;
    m_hooks.visibilityChanged();
    if (m_overridden) {
      setNamed(m_overrideName.c_str());
      m_hooks.restored();
    } else {
      restoreClient();
    }
  }

  void CursorImage::show() {
    reveal();
    updateHideTimer();
  }

  void CursorImage::noteTyping() {
    if (config().input.cursor.hideWhenTyping) {
      hide();
    }
  }

  void CursorImage::hide() {
    // Detaching the cursor surface in the middle of an implicit pointer grab
    // disrupts simultaneous mouse and keyboard input in games and other
    // interactive clients. The release restarts the inactivity timer, and a
    // later keypress can hide the cursor normally.
    if (m_hidden || m_seat.seat()->pointer_state.button_count != 0) {
      return;
    }
    m_hidden = true;
    wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
    m_hooks.visibilityChanged();
  }

  void CursorImage::updateHideTimer() {
    const int timeoutMs = config().input.cursor.hideTimeoutMs;
    if (timeoutMs == 0) {
      if (m_hideTimer != nullptr) {
        wl_event_source_timer_update(m_hideTimer, 0);
      }
      reveal();
      return;
    }
    if (m_hideTimer == nullptr) {
      m_hideTimer = wl_event_loop_add_timer(m_loop, onHideTimer, this);
      if (m_hideTimer == nullptr) {
        return;
      }
    }
    if (!m_hidden) {
      wl_event_source_timer_update(m_hideTimer, timeoutMs);
    }
  }

  int CursorImage::onHideTimer(void* data) {
    static_cast<CursorImage*>(data)->hide();
    return 0;
  }

  void CursorImage::setSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY) {
    if (!m_hidden) {
      wlr_cursor_set_surface(m_cursor, surface, hotspotX, hotspotY);
    }
    m_shownTheme = nullptr;
    m_shownName.clear();
  }

  void CursorImage::setNamed(const char* name) {
    if (!m_hidden) {
      if (m_overridden && name[0] == '\0') {
        // The picker draws its own cursor, including after a theme reload.
        wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
      } else {
        wlr_cursor_set_xcursor(m_cursor, m_theme, name);
      }
    }
    m_shownTheme = m_theme;
    m_shownName = name;
  }

  void CursorImage::setOverride(const char* name) {
    if (name == nullptr) {
      if (m_overridden) {
        restoreClient();
      }
      return;
    }
    if (m_overridden && m_overrideName == name) {
      return;
    }
    m_overridden = true;
    m_overrideName = name;
    setNamed(name);
  }

  void CursorImage::setDefault() {
    if (!m_overridden) {
      setNamed("default");
    }
  }

  void CursorImage::restoreClient() {
    m_overridden = false;
    m_overrideName.clear();
    m_client.apply();
    m_hooks.restored();
  }

} // namespace umbriel
