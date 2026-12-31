#pragma once

#include "config/config.h"
#include "scene/chrome_attachment.h"
#include "scene/ssd_frame_geometry.h"
#include "scene/surface_blur.h"
#include "scene/title_bar_icon.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct wlr_buffer;
struct clipped_region;

namespace umbriel {
  class EffectRegistry;
  class TabLabelCache;

  class SsdFrame final : public ViewChromeAttachment {
  public:
    SsdFrame(
        EffectRegistry& effects, wlr_scene_tree* parent, std::shared_ptr<TabLabelCache> labels,
        wlr_scene_tree* inputParent = nullptr
    );
    ~SsdFrame() override;
    void layout(const ViewChromeGeometry& geometry) override;
    void setFocused(bool focused) override;
    void setAlpha(float alpha) override;
    // Like surface blur, backdrop blur follows lifecycle fades independently of the chrome's drag opacity.
    void setAlphas(float chromeAlpha, float blurAlpha);
    // Multiplies the buttons' opacity on top of the chrome's: an overview card fades out buttons it cannot press.
    void setButtonAlpha(float alpha);
    void setOpaqueBorderInset(int inset) override;
    void reloadConfig() override;
    void setTitle(std::string_view title);
    void setResizable(bool resizable);
    void setMaximizeEnabled(bool enabled);
    // The buttons to show, from the title outward.
    void setButtons(std::span<const TitleBarButton> buttons);
    void setMaximized(bool maximized);
    void setHovered(SsdFramePart part);
    void setPressed(SsdFramePart part);
    void setBlurOptions(const SurfaceBlurOptions& options);
    void setBlurLive(bool live);
    wlr_scene_blur* blurNode() const { return m_blur; }
    void setStyle(const AppearanceConfig::TitleBar& style);
    void setColors(const ColorsConfig::TitleBar& colors);
    bool maximizeEnabled() const { return m_maximizeEnabled; }
    int titleBarHeight() const { return m_geometry.titleBarHeight; }
    bool contains(const wlr_scene_node* node) const;
    SsdFramePoint pointAt(double x, double y) const;
    void snapshot(wlr_scene_tree* parent) const;
    std::unique_ptr<ViewChromeAttachment> makePreview(wlr_scene_tree* parent) const override;
    void syncPreview(ViewChromeAttachment& preview) const override;

  private:
    void redraw();
    void updateColors();
    void updateButtonIcon(TitleBarButton button, const std::array<float, 4>& color, float alpha, bool visible);
    void setLabelBuffer(wlr_buffer* buffer);
    std::span<const TitleBarButton> visibleButtons() const;
    TitleBarButtonRow buttonRow() const;
    void updateBlur();
    void configureBlur(wlr_scene_blur* blur, bool backdrop) const;
    clipped_region frameClip(int x, int y, int outset = 0) const;
    void clipBuffer(wlr_scene_buffer* buffer) const;
    int zoomed(int value) const;
    EffectRegistry& m_effects;
    wlr_scene_tree* m_backgroundTree = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    // Invisible resize bands stay outside the window's animation capture bounds.
    wlr_scene_tree* m_gripTree = nullptr;
    wlr_scene_rect* m_background = nullptr;
    wlr_scene_rect* m_separator = nullptr;
    wlr_scene_blur* m_blur = nullptr;
    fx_effect_shader* m_backdrop = nullptr;
    SurfaceBlurOptions m_blurOptions;
    bool m_blurLive = false;
    wlr_scene_buffer* m_label = nullptr;
    // The label buffer m_label shows, locked so an unchanged label is recognized and keeps its uploaded texture.
    wlr_buffer* m_labelBuffer = nullptr;
    wlr_scene_rect* m_close = nullptr;
    wlr_scene_rect* m_maximize = nullptr;
    wlr_scene_rect* m_minimize = nullptr;
    std::array<wlr_scene_buffer*, kTitleBarButtonCount> m_icons{};
    // Keep a consumer lock for snapshots and renderer recovery after the scene uploads an icon's texture.
    std::array<wlr_buffer*, kTitleBarButtonCount> m_iconBuffers{};
    std::array<std::array<float, 4>, kTitleBarButtonCount> m_iconColors{};
    std::array<int, kTitleBarButtonCount> m_iconSizes{};
    std::array<TitleBarGlyph, kTitleBarButtonCount> m_iconGlyphs{};
    std::vector<TitleBarButton> m_buttons;
    AppearanceConfig::TitleBar m_style = config().appearance.titleBar;
    ColorsConfig::TitleBar m_colors = config().colors.titleBar;
    std::array<wlr_scene_rect*, 4> m_grips{};
    std::shared_ptr<TabLabelCache> m_labels;
    ViewChromeGeometry m_geometry;
    std::string m_title;
    bool m_focused = false;
    bool m_resizable = false;
    bool m_maximizeEnabled = true;
    bool m_maximized = false;
    bool m_preview = false;
    // Configuration a preview last redrew for. Previews sync on every overview layout and redraw only after a reload.
    uint64_t m_configGeneration = 0;
    int m_opaqueBorderInset = 0;
    float m_alpha = 1.0F;
    float m_blurAlpha = 1.0F;
    float m_buttonAlpha = 1.0F;
    SsdFramePart m_hovered = SsdFramePart::None;
    SsdFramePart m_pressed = SsdFramePart::None;
  };
} // namespace umbriel
