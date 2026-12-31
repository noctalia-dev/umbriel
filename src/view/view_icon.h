#pragma once

#if UMBRIEL_HAS_XWAYLAND
#include "xwayland/wm_icon.h"
#endif

#include <cstdint>
#include <optional>
#include <string>

struct wlr_xdg_toplevel_icon_v1;
struct wlr_xdg_toplevel_icon_v1_buffer;

namespace umbriel {

  class Overview;
  class ToplevelIconProtocol;
  class View;

  // The icon a window carries: a name or pixels its client staged, or the X server's property.
  class ViewIcon {
  public:
    struct BufferInfo {
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t scale = 0;
      uint32_t format = 0;
    };
    struct [[nodiscard]] ExportedShm {
      int fd = -1;
      uint32_t width = 0;
      uint32_t height = 0;
      uint32_t stride = 0;
      uint32_t format = 0;
    };

    ViewIcon(View& view, Overview& overview, ToplevelIconProtocol& icons);
    ~ViewIcon();

    ViewIcon(const ViewIcon&) = delete;
    ViewIcon& operator=(const ViewIcon&) = delete;

    const std::string& name() const { return m_name; }
    uint64_t serial() const { return m_serial; }
    std::optional<BufferInfo> bufferInfo() const;
    std::optional<ExportedShm> exportShm() const;
    // Stages an xdg-toplevel-icon-v1 update; takes effect on the next wl_surface.commit.
    void stage(wlr_xdg_toplevel_icon_v1* icon);
#if UMBRIEL_HAS_XWAYLAND
    // Re-read the size of the X11 window's _NET_WM_ICON and announce a set or cleared icon to observers.
    void syncXwayland();
#endif
    void applyPending();

    // The entry with the most pixels, or null without a usable one.
    static const wlr_xdg_toplevel_icon_v1_buffer* bestBuffer(const wlr_xdg_toplevel_icon_v1* icon);

  private:
    void notifyChanged();

    View& m_view;
    Overview& m_overview;
    ToplevelIconProtocol& m_icons;

    wlr_xdg_toplevel_icon_v1* m_xdgIcon = nullptr;
    wlr_xdg_toplevel_icon_v1* m_pending = nullptr;
    bool m_hasPending = false;
    std::string m_name;
    uint64_t m_serial = 0;
#if UMBRIEL_HAS_XWAYLAND
    std::optional<WmIconSize> m_xwaylandSize;
#endif
  };

} // namespace umbriel
