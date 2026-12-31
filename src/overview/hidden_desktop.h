#pragma once

#include "focus/desktop.h"
#include "scene/scene_context.h"

#include <memory>
#include <span>
#include <vector>

namespace umbriel {

  class OutputPresentation;
  class WorkspaceGroup;
  struct SwipePick;

  // The real desktop while the overview stands in for it: its scene roots are disabled and its scratchpads put away,
  // and both come back once, when the overview goes.
  class HiddenDesktop {
  public:
    HiddenDesktop(const SceneContext& scene, const Desktop& desktop) : m_scene(scene), m_desktop(desktop) {}
    HiddenDesktop(const HiddenDesktop&) = delete;
    HiddenDesktop& operator=(const HiddenDesktop&) = delete;

    // Brings every output's workspaces to rest where the cards start from, on the workspace a swipe was headed for.
    void settle(const SwipePick& swipe) const;
    // The pads fade out over the opening overview instead of vanishing under it.
    void hidePads();
    // An abandoned opening shows the pads it hid again.
    void setPadsReturn(bool padsReturn) { m_padsReturn = padsReturn; }
    // Gives every window, on hidden workspaces too, the home tree and presented box its card is drawn from.
    void presentWindows() const;
    void hide(bool bottomLayerMirrored);
    void show();
    // Shows the pads again when they return. The focus restore that follows lands on a restored active pad.
    void returnPads();

    // A filmstrip still travelling to its active workspace when the overview goes.
    struct Slide {
      WorkspaceGroup* group = nullptr;
      double offset = 0;
      double velocity = 0;
    };
    static std::vector<Slide> travelling(std::span<const std::unique_ptr<OutputPresentation>> outputs);
    // Arranges the visible workspaces where the cards landed, and lets the real slide take over from the filmstrip.
    void resume(std::span<const Slide> slides) const;

  private:
    SceneContext m_scene;
    Desktop m_desktop;
    bool m_hidden = false;
    bool m_padsReturn = false;
  };

} // namespace umbriel
