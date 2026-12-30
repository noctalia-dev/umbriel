#pragma once

#include "core/dirty.h"
#include "core/session_context.h"
#include "focus/desktop.h"
#include "output/output_content.h"

struct wlr_scene_output_state_options;

namespace umbriel {

  class DesktopChrome;
  class DesktopOutput;
  class EffectRegistry;
  class FocusManager;
  class ShellMaterial;

  // Brings the desktop up to date on an output before its frame is built: the layers, then the layout in the area they
  // leave, then the chrome over both, and how fullscreen windows stack against the shell.
  class DesktopFrame {
  public:
    DesktopFrame(
        const SessionContext& session, const Desktop& desktop, ShellMaterial& material, FocusManager& focus,
        const EffectRegistry& effects, DesktopChrome& chrome
    );

    DesktopFrame(const DesktopFrame&) = delete;
    DesktopFrame& operator=(const DesktopFrame&) = delete;

    const OutputContent& content() const { return m_content; }

    // Rebuilds what the output recorded as stale.
    void flush(DesktopOutput& output);
    // Configures every layer surface on the output and derives the area the layout gets.
    void arrangeLayers(DesktopOutput& output);
    // What follows the animation clock and the finished arrangement. `effectsStamped` when persistent effects draw at a
    // new time.
    void refresh(DesktopOutput& output, bool effectsStamped);

    // The pair of workspaces a slide composites into one frame.
    void stageReveal(const DesktopOutput& output, wlr_scene_output_state_options& options) const;
    // Resumes the slide as separate native animations, for a frame built without that pair.
    void abandonReveal(const DesktopOutput& output) const;
    // The shell's top layer went back below the scratchpads.
    void topLayerSettled(DesktopOutput& output);

  private:
    bool fullscreenCovers(const DesktopOutput& output) const;
    void stackFullscreen(DesktopOutput& output);
    void refreshDimming(const DesktopOutput& output, bool effectsStamped) const;

    SessionContext m_session;
    Desktop m_desktop;
    OutputContent m_content;
    ShellMaterial& m_material;
    FocusManager& m_focus;
    const EffectRegistry& m_effects;
    DesktopChrome& m_chrome;
  };

} // namespace umbriel
