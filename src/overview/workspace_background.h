#pragma once

#include "overview/desktop_mirrors.h"

struct wlr_scene_rect;
struct wlr_scene_shadow;

namespace umbriel {

  struct PreviewMetrics;

  // One workspace preview's backdrop: a flat fill with its shadow, and the output's desktop copied over it when
  // `[overview] workspace_wallpaper` is on. The fill is what an output with an empty desktop shows.
  class WorkspaceBackground {
  public:
    WorkspaceBackground(wlr_scene_tree* parent, DesktopMirrors& mirrors);
    ~WorkspaceBackground();
    WorkspaceBackground(const WorkspaceBackground&) = delete;
    WorkspaceBackground& operator=(const WorkspaceBackground&) = delete;

    // Backdrops round like windows at full size, growing in from the square desktop.
    static int radiusAt(double level);

    struct Placement {
      // Where the backdrop shows, in layout coordinates.
      wlr_fbox box{};
      int radius = 0;
      // How far the overview is open, which fades the fill and shadow in.
      double level = 1.0;
      // Crops an output-spanning copy to cover the box and round with it, instead of scaling it to the box. The whole
      // backdrop then moves as one, taking what hangs under tree() along.
      bool cover = false;
      double shadowScale = 1.0;
      float wallpaperOpacity = 1.0F;
      // Copies of bottom-layer surfaces, such as desktop widgets.
      float bottomLayerOpacity = 1.0F;
    };
    void layout(const PreviewMetrics& metrics, const Placement& placement);
    void hide();

    // Null when the scene could not allocate the backdrop.
    wlr_scene_tree* tree() const { return m_tree; }
    bool shown() const;
    // Holds the fill and copies, clipped to the box.
    wlr_scene_tree* content() const { return m_content; }

  private:
    void layoutShadow(const Placement& placement, const wlr_box& anchor);
    void layoutFill(const Placement& placement, const wlr_box& local);

    DesktopMirrors& m_mirrors;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_content = nullptr;
    wlr_scene_shadow* m_shadow = nullptr;
    wlr_scene_rect* m_fill = nullptr;
    DesktopMirrors::Viewport* m_viewport = nullptr;
  };

} // namespace umbriel
