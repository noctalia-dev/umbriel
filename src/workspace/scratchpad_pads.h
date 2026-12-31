#pragma once

#include "core/animated_value.h"
#include "scene/scene_context.h"
#include "workspace/scratchpad_backdrop.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class DesktopOutput;
  class ScratchpadRoster;
  class View;
  class Workspace;
  struct ScratchpadConfig;

  // One named scratchpad and what it shows.
  struct Scratchpad {
    std::string name;
    DesktopOutput* output = nullptr;
    bool visible = false;
    // The pad's own visibility fade. Its backdrop and its closing members follow it, independently of any other pad
    // on the same output.
    AnimatedValue fade;
    // Windows launched on the output join the pad. Explicit workspace focus ends that, an empty pad does not.
    bool active = false;
    // While visible, the one member shown in place of all of them; null when every member shows.
    View* solo = nullptr;
    // Until when the command that fills the empty pad may still open its window.
    std::chrono::steady_clock::time_point spawnDeadline;
    std::optional<wlr_box> usableArea;
    // Exists exactly while `output` is set; the windows of a pad without an output have no workspace.
    std::unique_ptr<Workspace> workspace;

    // Whether `view`, a member, is on screen.
    bool presents(const View* view) const;
    // How far the pad has faded in, from 0 to 1.
    double shown() const;
  };

  // Every scratchpad, which of them shows on which output, and what that does to the output: its backdrop, its input
  // and the stacking of the scratchpads' tree.
  class ScratchpadPads {
  public:
    ScratchpadPads(SceneContext scene, const ScratchpadRoster& roster);
    ~ScratchpadPads();

    ScratchpadPads(const ScratchpadPads&) = delete;
    ScratchpadPads& operator=(const ScratchpadPads&) = delete;

    using Map = std::map<std::string, Scratchpad, std::less<>>;
    Map& all() { return m_pads; }
    const Map& all() const { return m_pads; }
    // Adds the pads of `names` that do not exist yet.
    void add(const std::set<std::string, std::less<>>& names);

    Scratchpad* find(std::string_view name);
    const Scratchpad* find(std::string_view name) const;
    Scratchpad* shownOn(const DesktopOutput* output);
    const Scratchpad* shownOn(const DesktopOutput* output) const;

    // The workspace that arranges scratchpad `name`'s windows, or null while the pad has no output.
    Workspace* workspaceOf(std::string_view name) const;
    // The workspace of the pad shown on an output, regardless of keyboard focus.
    Workspace* visibleWorkspaceOn(const DesktopOutput* output) const;
    // Every scratchpad workspace that exists. None is in an output's inventory, so passes over those add these.
    std::vector<Workspace*> workspaces() const;
    // Re-resolve each scratchpad workspace's layout from [layout] and its [[scratchpad]] `layout` keys.
    void refreshLayouts();
    DesktopOutput* presentationOutput(std::string_view name, DesktopOutput* fallback) const;
    // The pad a launch made while `name` is shown joins: `name`, or empty when that pad does not capture launches.
    std::string_view launchDestination(std::string_view name) const;
    // The pad windows launched on `output` join, or empty. Launch context survives an empty pad. Explicit workspace
    // focus relinquishes it on that output.
    std::string_view activeOn(const DesktopOutput* output) const;
    void deactivateOn(const DesktopOutput* output);
    // Whether the scratchpad shown on `output` is modal: it owns the output's input, so windows behind it get neither
    // pointer nor focus, and it draws the backdrop.
    bool modalOn(const DesktopOutput* output) const;
    // Whether the scratchpad shown on `output` stays up when the output switches workspace.
    bool stickyOn(const DesktopOutput* output) const;
    // The animated visibility fade of the scratchpad arranging `workspace`, 0 when it is not a scratchpad workspace.
    // A closing member's snapshot follows it so a pad hidden mid-close takes the snapshot with it.
    [[nodiscard]] float fadeFor(const Workspace* workspace) const;

    // Retarget the pad's own fade to its visibility, animating the transition when configured, and refresh its output's
    // backdrop.
    void retargetFade(Scratchpad& pad, bool animateTransition = true);
    // Advances the fades. True when one moved.
    bool tick(double nowMsec);
    bool animating() const;
    bool animatingOn(const DesktopOutput* output) const;

    void updateBackdrop(DesktopOutput* output);
    void releaseBackdrop(const DesktopOutput& output) { m_backdrop.release(output); }
    // Lift every scratchpad above fullscreen windows, below pinned ones, while a pad shown or fading on an output
    // shares it with a fullscreen window or holds one; otherwise keep them below panels. Pads share one tree, so the
    // lift is global. `windowsFading` tells whether a window of a pad on the output still fades.
    void updateStacking(const std::function<bool(const DesktopOutput*)>& windowsFading) const;

  private:
    // The modal pad with the greatest fade on `output`: it owns the output's dim and blur, whose shader binds to its
    // fade. Null when no modal pad is there.
    const Scratchpad* backdropOwner(const DesktopOutput* output) const;

    SceneContext m_scene;
    const ScratchpadRoster& m_roster;
    Map m_pads;
    ScratchpadBackdrop m_backdrop;
  };

  // A pad's `[[scratchpad]]` definition, or null when it has none, as the implicit pad does.
  const ScratchpadConfig* scratchpadDefinition(std::string_view name);
  bool scratchpadAnimationsEnabled();

} // namespace umbriel
