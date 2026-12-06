#pragma once

#include "config/config.h"
#include "scene/adaptive_sampling.h"
#include "scene/ssd_frame_geometry.h"
#include "scene/surface_blur.h"
#include "scene/title_bar_icon.h"
#include "view/chrome_attachment.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wl_event_loop;
struct wl_event_source;
struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct clipped_region;

namespace umbriel {
  class ColorManager;
  struct TabLabel;
  class TabLabelCache;

  class SsdFrame final : public ViewChromeAttachment {
  public:
    // `loop` only drives the fallback that reads an edge whose acquire fence never signals; a preview has none.
    SsdFrame(
        wlr_scene_tree* parent, std::shared_ptr<TabLabelCache> labels, wlr_scene_tree* inputParent = nullptr,
        ColorManager* colors = nullptr, wl_event_loop* loop = nullptr
    );
    ~SsdFrame() override;
    void layout(const ViewChromeGeometry& geometry) override;
    void setFocused(bool focused) override;
    void setAlpha(float alpha) override;
    // Like surface blur, backdrop blur follows lifecycle fades independently of the chrome's drag opacity.
    void setAlphas(float chromeAlpha, float blurAlpha);
    void setOpaqueBorderInset(int inset);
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
    void setStyle(const Config::Appearance::TitleBar& style);
    void setColors(const Config::Colors::TitleBar& colors);
    // The window content an adaptive bar takes its color from, and that window's geometry in surface-local
    // coordinates. Borrowed: the view owns the surface.
    void setContentSurface(wlr_surface* surface, const wlr_box& geometry);
    // Re-reads the strip after the window committed, with the geometry the commit left behind.
    void syncContent(const wlr_box& geometry);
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
    void updateAdaptive(bool fromCommit);
    // Resolves the fill and repaints if contrast inputs changed; returns true when it repainted.
    bool refreshFill(bool fromCommit);
    void hideAdaptive();
    TitleBarColorSource colorSource() const;
    bool stripTouched(const wlr_fbox& box) const;
    bool stripFenceSignalled() const;
    // Re-measures sampled spans: index 0 = title, 1 + index = bare button.
    void cacheSampleSpans(const TitleBarLayout& layout, int labelX, int labelWidth);
    // Reads one union box and averages each span out of the same pixels.
    std::array<StripSample, 1 + kTitleBarButtonCount>
    readSampleRegions(const std::array<wlr_fbox, 1 + kTitleBarButtonCount>& boxes);
    void armStripFallback(std::uint32_t delayMsec);
    static int onStripFallbackTimer(void* data);
    wlr_buffer* averageBufferFor(const std::array<float, 4>& color);
    std::optional<std::array<float, 4>> barFillColor() const;
    std::array<float, 4> fillAsShown(const std::array<float, 4>& fill) const;
    std::optional<std::array<float, 4>> displayedBarColor() const;
    std::optional<std::array<float, 4>> glyphBackground(TitleBarButton which) const;
    std::array<float, 4> resolvedTitleColor() const;
    void allowInPlaceDamage(wlr_buffer* buffer);
    void withdrawInPlaceDamage();
    void holdBuffer(wlr_buffer*& slot, wlr_buffer* buffer);
    void setLabelBuffer(wlr_buffer* buffer);
    void updateButtonIcon(
        TitleBarButton button, const std::array<float, 4>& color, float alpha, bool visible,
        const std::optional<std::array<float, 4>>& outline
    );
    std::span<const TitleBarButton> visibleButtons() const;
    // The title with `color`'s alpha scaled by `alpha`, re-measuring `parts` against the line's height. `shadowed`
    // paints the dark edge into the same buffer, so the bar carries one node and one texture per title.
    const TabLabel* measureTitle(
        const std::array<float, 4>& color, float alpha, TitleBarLayout& parts, int radius, bool shadowed
    ) const;
    void updateBlur();
    clipped_region frameClip(int x, int y, int outset = 0) const;
    void clipBuffer(wlr_scene_buffer* buffer) const;
    int zoomed(int value) const;
    wlr_scene_tree* m_backgroundTree = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    // Invisible resize bands stay outside the window's animation capture bounds.
    wlr_scene_tree* m_gripTree = nullptr;
    wlr_scene_rect* m_background = nullptr;
    wlr_scene_blur* m_blur = nullptr;
    SurfaceBlurOptions m_blurOptions;
    bool m_blurLive = false;
    wlr_scene_buffer* m_label = nullptr;
    // Consumer locks on the title: the scene drops its own after uploading, snapshots copy this, and an unchanged
    // label is recognized by the buffer it keeps.
    wlr_buffer* m_labelBuffer = nullptr;
    // Paints the bar with the top strip of the window content; kept below the label and above the palette color.
    wlr_scene_buffer* m_adaptive = nullptr;
    wlr_surface* m_content = nullptr;
    wlr_box m_contentGeometry{};
    // Whether the mirrored buffer carries the mark that lets wlroots reuse its texture for in-place shm damage.
    bool m_inPlaceDamage = false;
    // A read the cadence or an unsignalled fence held back: the fallback timer or the next update still owes it.
    bool m_stripDeferred = false;
    AdaptiveSampling m_sampling;
    // Bumped on every commit, so a fence that was read anyway is not read again until the client commits anew.
    std::uint64_t m_commitGeneration = 0;
    // Runs the fallback for a read the loop would otherwise owe until the next commit; a preview has no loop.
    wl_event_loop* m_loop = nullptr;
    wl_event_source* m_stripTimer = nullptr;
    // The title plus a little slack, then one span per shown button, in logical pixels from the bar's left edge. An
    // empty span (width 0) samples nothing.
    std::array<SampleSpan, 1 + kTitleBarButtonCount> m_sampleSpans{};
    // The region the last read covered, per span, so a title or button row that moves re-reads where it now sits.
    std::array<wlr_fbox, 1 + kTitleBarButtonCount> m_sampleBoxes{};
    // What the strip node last mirrored, so an unrelated commit costs nothing.
    wlr_buffer* m_adaptiveBuffer = nullptr;
    wlr_fbox m_adaptiveStrip{};
    std::optional<std::array<float, 4>> m_averageColor;
    // Per-span readback state in window mode: index 0 = title, 1 + index = button.
    std::array<StripSample, 1 + kTitleBarButtonCount> m_samples{};
    // The color baked into `m_averageBuffer`, which may lag `m_averageColor`.
    std::array<float, 4> m_averageBufferColor{};
    wlr_buffer* m_averageBuffer = nullptr;
    std::vector<uint32_t> m_stripPixels;
    TitleBarColorSource m_adaptiveMode = TitleBarColorSource::Fixed;
    bool m_contrastSampling = false;
    ColorManager* m_colorManager = nullptr;
    wlr_scene_rect* m_close = nullptr;
    wlr_scene_rect* m_maximize = nullptr;
    wlr_scene_rect* m_minimize = nullptr;
    std::array<wlr_scene_buffer*, kTitleBarButtonCount> m_icons{};
    // Keep a consumer lock for snapshots and renderer recovery after the scene uploads an icon's texture.
    std::array<wlr_buffer*, kTitleBarButtonCount> m_iconBuffers{};
    std::array<std::array<float, 4>, kTitleBarButtonCount> m_iconColors{};
    std::array<std::optional<std::array<float, 4>>, kTitleBarButtonCount> m_iconOutlines{};
    std::array<int, kTitleBarButtonCount> m_iconSizes{};
    std::array<TitleBarGlyph, kTitleBarButtonCount> m_iconGlyphs{};
    std::vector<TitleBarButton> m_buttons;
    Config::Appearance::TitleBar m_style = config().appearance.titleBar;
    Config::Colors::TitleBar m_colors = config().colors.titleBar;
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
    SsdFramePart m_hovered = SsdFramePart::None;
    SsdFramePart m_pressed = SsdFramePart::None;
  };
} // namespace umbriel
