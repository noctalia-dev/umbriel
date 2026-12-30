#pragma once

#include "config/config.h"
#include "scene/ssd_frame.h"
#include "view/decoration.h"
#include "view/shell_role.h"

#include <memory>
#include <optional>
#include <vector>

struct wlr_scene_tree;
struct wlr_xdg_toplevel_decoration_v1;

namespace umbriel {

  class EffectRegistry;
  class StateEvents;
  class View;
  struct ResolvedWindowRule;
  struct ViewServices;

  // Everything drawn around a window's content: borders, shadow, title bar and attached chrome, and the corners the
  // surface itself is rounded by.
  class ViewChrome {
  public:
    ViewChrome(View& view, const ViewServices& services);

    ViewChrome(const ViewChrome&) = delete;
    ViewChrome& operator=(const ViewChrome&) = delete;

    // Called when the decoration object is created or destroyed (null) and for each mode request.
    void setXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration);
    void setLegacyPreference(std::optional<bool> serverSide);
    int titleBarHeight() const;
    // The title bar, or the attached chrome, that shares this window's frame.
    ChromeFrame frame() const;
    void syncSsdFrame();
    SsdFramePoint pointAt(double lx, double ly) const;
    SsdFrame* ssdFrame() const { return m_ssdFrame.get(); }
    // Chrome carried beside the borders, its scene nodes under parent(). Replacing it destroys the previous one.
    void setAttachment(std::unique_ptr<ViewChromeAttachment> attachment);
    ViewChromeAttachment* attachment() const { return m_attachment.get(); }
    wlr_scene_tree* parent() const;
    void updateBorderGeometry();
    void updateBorderGeometry(int contentWidth, int contentHeight);
    SurfaceSize contentSize() const;
    // Lay the chrome attachment out around content of that size, which is remembered for later relayouts.
    void layoutAttachment(int contentWidth, int contentHeight);
    // The opacity chrome fades with.
    float alpha() const;
    void applyCornerRadius();
    void updateShadow();
    void updateShadow(int contentWidth, int contentHeight);
    // Show the borders and refresh everything derived from them. The four steps are always wanted together: a ring that
    // exists but was never given a geometry draws at 0x0, and the surface radius and effects follow the ring.
    void showBorders(bool enabled);
    // True while the border ring exists and is showing. Fullscreen keeps the
    // tree but disables it, so the pointer alone does not answer this.
    bool decorated() const;
    // Border thickness actually being drawn, 0 when undecorated. Follows the window's own border_width rule when it
    // sets one, the global appearance.border_width otherwise.
    int borderInset() const;
    // Radius to round the surface itself by: a fullscreen window is square even
    // though its borders are only hidden, not destroyed.
    int surfaceRadius() const;
    int tuckedSurfaceRadius() const;
    void applyBorderColors();
    bool wantsTitleBar(TitleBarMode mode) const;
    // Sends the decoration mode when it differs from the last one sent.
    void syncXdgDecorationMode(TitleBarMode mode);
    void reloadConfig();
    void refreshTitleBar();
    // Hand the frame the configured buttons this window can use now: minimize only while it can minimize.
    void syncTitleBarButtons();
    ViewDecoration& decoration() { return m_decoration; }
    const ViewDecoration& decoration() const { return m_decoration; }
    // A rule's title bar mode, buttons, style and colors.
    void applyRule(const ResolvedWindowRule& rule);
    // The title bar a window would have under `rule`, before it is applied.
    int ruledTitleBarHeight(const ResolvedWindowRule& rule) const;
    void createNodes();
    void windowUnmapped();
    // Releases every node under the frame while the frame still exists.
    void destroyNodes();
    const std::optional<TitleBarMode>& titleBarMode() const { return m_titleBarMode; }
    const AppearanceConfig::TitleBar& titleBarStyle() const { return m_titleBarStyle; }
    const ColorsConfig::TitleBar& titleBarColors() const { return m_titleBarColors; }
    int contentWidth() const { return m_contentWidth; }
    int contentHeight() const { return m_contentHeight; }

  private:
    int opaqueBorderInset() const;

    View& m_view;
    EffectRegistry& m_effectRegistry;
    StateEvents& m_events;

    ViewDecoration m_decoration;
    std::unique_ptr<ViewChromeAttachment> m_attachment;
    std::unique_ptr<SsdFrame> m_ssdFrame;
    wlr_xdg_toplevel_decoration_v1* m_xdgDecoration = nullptr;
    std::optional<bool> m_xdgPreference;
    std::optional<bool> m_legacyPreference;
    std::optional<TitleBarMode> m_titleBarMode;
    // A window rule's title_bar_buttons, which replaces [appearance.title_bar] buttons.
    std::optional<std::vector<TitleBarButton>> m_titleBarButtons;
    AppearanceConfig::TitleBar m_titleBarStyle;
    ColorsConfig::TitleBar m_titleBarColors;
    int m_contentWidth = 0;
    int m_contentHeight = 0;
    int m_surfaceOpaqueBorderInset = 0;
  };

} // namespace umbriel
