#include "scene/tab_bar_style.h"

namespace umbriel {

  TabBarStyle resolveTabBarStyle(const Config& config) {
    const Config::Appearance::TabBar& bar = config.appearance.tabBar;
    return {
        .style = bar.style,
        .titles = !bar.titleFormat.empty(),
        .position = bar.position,
        .framed = bar.framed,
        .height = bar.height,
        .font = bar.font,
        .padding = bar.padding,
        .tabGap = bar.tabGap,
        .cornerRadius = bar.cornerRadius >= 0 ? bar.cornerRadius : config.appearance.cornerRadius,
        .titleAlign = bar.titleAlign,
        .colors = config.colors.tabBar,
    };
  }

} // namespace umbriel
