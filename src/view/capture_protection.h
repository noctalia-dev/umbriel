#pragma once

#include <functional>

namespace umbriel {

  class ClientFrames;
  class DesktopOutputs;
  class View;
  class ViewRegistry;
  class WorkspaceDisplacement;

  // Which windows captures leave out: those a rule, their workspace or a window they belong to blocks.
  class CaptureProtection {
  public:
    CaptureProtection(
        ViewRegistry& views, const DesktopOutputs& outputs, const WorkspaceDisplacement& displacement,
        ClientFrames& frames, std::function<void()> changed
    );

    CaptureProtection(const CaptureProtection&) = delete;
    CaptureProtection& operator=(const CaptureProtection&) = delete;

    // Something `changed` is protected by may have changed. Windows it is the parent of follow.
    void refresh(const View& changed);

  private:
    bool blocked(const View& view) const;

    ViewRegistry& m_views;
    const DesktopOutputs& m_outputs;
    const WorkspaceDisplacement& m_displacement;
    ClientFrames& m_frames;
    // X11 menus follow the window they opened from.
    std::function<void()> m_changed;
  };

} // namespace umbriel
