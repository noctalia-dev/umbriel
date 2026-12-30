#pragma once

#include <array>
#include <optional>

namespace umbriel {

  // Every color Umbriel draws, each an independent literal. `background`
  // through `error` are the palette Umbriel's own panels paint with: the
  // cheatsheet, the diagnostics banner, the quit confirmation, and overview
  // badge text.
  struct ColorsConfig {
    struct TitleBar {
      std::array<float, 4> background{0.1607843F, 0.1607843F, 0.2F, 1.0F};
      std::array<float, 4> backgroundUnfocused{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
      std::array<float, 4> text{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
      std::array<float, 4> textUnfocused{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
      std::array<float, 4> close{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      std::array<float, 4> closeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> closeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> maximize{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> maximizeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> maximizeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> minimize{1.0F, 0.8196078F, 0.4F, 1.0F};
      std::array<float, 4> minimizeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> minimizeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      bool operator==(const TitleBar&) const = default;
    } titleBar;
    std::array<float, 4> background{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
    std::array<float, 4> textPrimary{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
    std::array<float, 4> textMuted{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
    std::array<float, 4> accentPrimary{0.4784314F, 0.6392157F, 1.0F, 1.0F};
    std::array<float, 4> accentSecondary{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
    std::array<float, 4> warning{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
    std::array<float, 4> error{1.0F, 0.4196078F, 0.4196078F, 1.0F};
    // Drop-target preview during a drag.
    std::array<float, 4> insertHint{0.4980392F, 0.7843137F, 1.0F, 0.5019608F};
    // Fullscreen gaps and the lock screen.
    std::array<float, 4> backdrop{0.0F, 0.0F, 0.0F, 1.0F};
    std::array<float, 4> shadow{0.0F, 0.0F, 0.0F, 0.4980392F};

    struct Border {
      std::array<float, 4> focused{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> unfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
      // No focus variant.
      std::array<float, 4> outer{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
      bool operator==(const Border&) const = default;
    } border;

    struct Overview {
      // Composited over the desktop background while the overview is visible.
      std::array<float, 4> backgroundTint{0.0627451F, 0.0627451F, 0.0784314F, 0.1882353F};
      // Rounded background behind each workspace; alpha controls opacity.
      std::array<float, 4> workspaceBackground{0.0F, 0.0F, 0.0F, 0.2666667F};
      std::array<float, 4> badge{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      // Shadow color for workspace previews and spread thumbnails; when omitted, follows colors.shadow.
      std::optional<std::array<float, 4>> shadow;
      bool operator==(const Overview&) const = default;
    } overview;

    struct TabBar {
      // Every tab that is neither shown nor urgent.
      std::array<float, 4> background{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
      std::array<float, 4> text{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
      // The shown tab of the focused column.
      std::array<float, 4> active{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> activeText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      // The shown tab of any other column.
      std::array<float, 4> activeUnfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
      std::array<float, 4> activeUnfocusedText{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
      // A hidden tab whose window asks for attention.
      std::array<float, 4> urgent{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      std::array<float, 4> urgentText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      // Between the slots of a joined or framed bar.
      std::array<float, 4> tabGap{0.0509804F, 0.0509804F, 0.0627451F, 1.0F};
      bool operator==(const TabBar&) const = default;
    } tabBar;

    bool operator==(const ColorsConfig&) const = default;
  };

  // Palette order shaders see through umbriel_palette_at: accent_primary, accent_secondary, warning, error.
  inline std::array<std::array<float, 4>, 4> effectPalette(const ColorsConfig& colors) {
    return {colors.accentPrimary, colors.accentSecondary, colors.warning, colors.error};
  }

} // namespace umbriel
