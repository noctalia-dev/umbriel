#pragma once

#include "core/animatable.h"
#include "workspace/scratchpad_away.h"
#include "workspace/scratchpad_fades.h"
#include "workspace/scratchpad_focus.h"
#include "workspace/scratchpad_pads.h"
#include "workspace/scratchpad_returns.h"
#include "workspace/scratchpad_roster.h"
#include "workspace/workspace_context.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class DesktopOutput;
  class View;
  class Workspace;
  class WorkspaceDisplacement;

  // The named scratchpads: which of them shows on which output, over the workspace there, and how windows join and
  // leave them. Each arranges its windows with a workspace of its own.
  class ScratchpadManager : public Animatable {
  public:
    struct Hooks {
      // Starts the command that fills an empty scratchpad.
      std::function<void(const char* command, std::string_view scratchpad)> launch;
      // The window the pointer is moving is leaving its scratchpad.
      std::function<void()> abandonGrab;
    };

    ScratchpadManager(WorkspaceContext context, WorkspaceDisplacement& displacement, Hooks hooks);
    ~ScratchpadManager() override;

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const DesktopOutput* output) const override;

    // Which pads there are and where they show.
    const ScratchpadPads& pads() const { return m_pads; }
    // A window of `output`'s workspace was focused explicitly: launches there no longer join the pad on show.
    void workspaceFocused(const DesktopOutput* output) { m_pads.deactivateOn(output); }
    // A config reload may have changed how pads arrange their windows.
    void refreshLayouts() { m_pads.refreshLayouts(); }

    bool contains(const View* view) const;
    DesktopOutput* outputFor(const View* view) const;
    // The workspace arranging `view`'s pad, resolving an attached dialog through its placement root; null when `view`
    // is not in a scratchpad.
    Workspace* workspaceFor(const View* view) const;
    std::string_view nameFor(const View* view) const;
    struct AutomaticAdmission {
      DesktopOutput* restoreOutput = nullptr;
      Workspace* restoreWorkspace = nullptr;
      DesktopOutput* focusOrigin = nullptr;
      std::optional<bool> restoreTiled;
      bool updateRestoreLocation = false;
    };
    DesktopOutput* restoreOutputFor(const View* view) const;
    [[nodiscard]] bool moveToScratchpad(View* view, std::string_view name, DesktopOutput* invokingOutput);
    [[nodiscard]] bool assignAutomatic(
        View* view, std::string_view name, DesktopOutput* placementOutput, const AutomaticAdmission& options
    );
    [[nodiscard]] bool assignFromParent(View* view, const View* parent, const AutomaticAdmission& options);
    // Hide the scratchpad shown on `output`, for a press on its backdrop. False when none is shown there.
    bool dismissOn(DesktopOutput* output);
    // Give the keyboard to the scratchpad shown on `output`, making it the launch destination again. False when none is
    // shown there.
    bool focusOn(DesktopOutput* output);
    bool refocusActive(DesktopOutput* output);
    // Show a scratchpad on the invoking output without changing keyboard focus. Naming `member` while the pad shows a
    // single window shows that member instead.
    bool summon(std::string_view name, DesktopOutput* invokingOutput, View* member = nullptr);
    bool toggle(std::string_view name, DesktopOutput* invokingOutput);
    // Hides every visible pad, remembering each so restoreHidden() can show it again as it was.
    void hideAll();
    // Shows again the pads the last hideAll() hid, with the window each showed alone and its focus claim.
    void restoreHidden();
    bool restoreFocused(std::string_view name);
    bool restoreToWorkspace(View* view, Workspace* workspace);
    // Start the scratchpad restore fade if `view` is now visible on an active workspace, or snap it opaque. A caller
    // that activates the workspace after the restore calls it again.
    void finishRestoreTransition(View& view) const;
    bool focusNext(std::string_view name);
    // Show one window of the scratchpad at a time: the one after (`direction` > 0) or before the window on show,
    // wrapping at the ends. A hidden pad shows its most recently focused window.
    bool showStep(std::string_view name, int direction, DesktopOutput* invokingOutput);
    // Show and hide on one key: hide the pad while `focus`, the seat's focused window, is one of its windows, bring it
    // here and focus it while another window has focus, and otherwise show only one window. That is the window after
    // (`direction` > 0) or before the one focused last when cycle() hid the pad, else the one focused last.
    bool cycle(std::string_view name, int direction, DesktopOutput* invokingOutput, const View* focus);
    View* focused(std::string_view name) const;
    bool hasFocus(std::string_view name) const;
    // The most recently focused window when that focus went to a scratchpad
    // and the window is still visible on `output`.
    View* focusedOn(const DesktopOutput* output) const;
    void noteFocus(View* view);
    void finishMove(View* view, DesktopOutput* output);
    void remove(View* view);
    void moveOutput(DesktopOutput* from, DesktopOutput* to);
    void releaseOutput(DesktopOutput* output);
    // Keep assigned scratchpads in output-local coordinates after the output
    // layout or usable area changes.
    void refreshOutputGeometry(DesktopOutput* output);
    // Restacks the pads against fullscreen windows; see ScratchpadPads::updateStacking().
    void updateStacking();
    void applyConfig();
    // Reconcile runtime scratchpads after a successful [[scratchpad]] reload.
    // Windows belonging to removed definitions return to their saved workspaces.
    void reconcileConfig();
    // Return entries to the output they were parked on. Entries whose output is still gone park on `fallback`.
    size_t restoreDisplaced(DesktopOutput* fallback);

  private:
    // A pad the last hideAll() hid.
    struct HiddenPad {
      std::string name;
      View* solo = nullptr;
      bool active = false;
    };

    // Whether a window of a pad on `output` still fades out.
    bool windowsFadeOn(const DesktopOutput* output) const;
    // The pad `view` belongs to, resolving an attached dialog through its placement root.
    const Scratchpad* padFor(const View* view) const;
    // Show only `member` of `pad` on the invoking output and focus it.
    bool showOnly(Scratchpad& pad, View* member, DesktopOutput* invokingOutput);
    enum class Admission { Interactive, Automatic };
    bool admit(
        View* view, std::string_view name, DesktopOutput* invokingOutput, Admission admission,
        const AutomaticAdmission& options
    );
    // Leaves the view at full opacity; an interactive restore fades it in with finishRestoreTransition().
    bool restoreView(View* view, DesktopOutput* fallback, bool focus, Workspace* target = nullptr);

    void setVisible(Scratchpad& pad, bool visible, bool animateTransition = true);
    // Only one pad shows per output: hides the one there unless it is `pad`.
    void clearOutputFor(const Scratchpad& pad, const DesktopOutput* output);
    // Moves the pad and its windows to `output`, or parks them with null. A move on request ends the wait for an output
    // the pad was displaced from.
    enum class PadMove : uint8_t { Requested, Displaced };
    void movePad(Scratchpad& pad, DesktopOutput* output, PadMove move, View* alreadyPositioned = nullptr);
    // Create, move, or drop the pad's workspace so it follows the pad's output.
    void syncWorkspace(Scratchpad& pad);

    const WorkspaceContext m_context;
    WorkspaceDisplacement& m_displacement;
    Hooks m_hooks;
    ScratchpadRoster m_roster;
    ScratchpadPads m_pads;
    ScratchpadFocus m_focus{m_roster};
    ScratchpadReturns m_returns;
    ScratchpadAway m_away;
    ScratchpadFades m_fades;
    std::vector<HiddenPad> m_hiddenByHideAll;
  };

} // namespace umbriel
