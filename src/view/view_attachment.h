#pragma once

#include "core/animated_value.h"

#include <cstdint>
#include <span>
#include <vector>

extern "C" {
#include <wayland-server-core.h>
}

struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_xdg_dialog_v1;

namespace umbriel {

  class FocusManager;
  class Overview;
  class SceneRoots;
  class ScratchpadManager;
  class SeatFocus;
  class StateEvents;
  class View;
  class ViewRegistry;
  struct ViewServices;

  // The windows a window belongs to and carries: the parent its client named, and dialogs and tools that are placed as
  // part of their parent.
  class ViewAttachment {
  public:
    ViewAttachment(View& view, const ViewServices& services);

    ViewAttachment(const ViewAttachment&) = delete;
    ViewAttachment& operator=(const ViewAttachment&) = delete;

    // Attachments share their parent's placement. X11 attaches tools, xdg-shell attaches modal dialogs.
    bool attached() const { return m_parent != nullptr; }
    bool utility() const;
    // The mapped window the client named as this one's parent (xdg parent or X11 WM_TRANSIENT_FOR), or null.
    View* shellParent() const;
    // The parent this window stacks with: attached to it, or on the same workspace or scratchpad.
    View* transientParent() const;
    // The views attached to this window, oldest first.
    std::span<View* const> children() const { return m_children; }
    // The window at the bottom of this one's attachment chain, which is where its placement lives; itself when it is
    // not attached.
    View* root();
    const View* root() const;
    // Modal groups send input to the topmost dialog. Tools and their parent take input independently.
    View* inputDelegate();
    bool blocked() const;
    // The toplevel's xdg-dialog-v1 object. Its modality can change or go away while the window is mapped.
    void setDialog(wlr_xdg_dialog_v1* dialog);
    void reconcile();
    // Resolve the declared parent, role and attachment rules together.
    bool wantsAttach();
    // Re-check the dialogs this window parents, whose `attach_to_parent` can come from this window's rules.
    void reconcileDialogs();
    // Remove this view from its parent's attachments, keeping the frame where it shows, and return the old parent.
    enum class Coords : std::uint8_t { WorkspaceLocal, Presented };
    View* unlink(Coords coords = Coords::WorkspaceLocal);
    // This view is going away: hand its attachments to its own parent, or let them go as floats.
    void releaseChildren();
    // Centre dialogs and preserve client offsets for tools.
    void layoutChildren();
    void syncModalShade();
    bool tickShade(double nowMsec);
    bool shadeFading() const { return m_modalShadeAlpha.animating(); }
    void createTree();
    // The window is destroyed: cuts every link, whichever end goes first.
    void release();
    wlr_scene_tree* tree() const { return m_tree; }
    View* parent() const { return m_parent; }

  private:
    static void onDialogSetModal(wl_listener* listener, void* data);
    static void onDialogDestroy(wl_listener* listener, void* data);
    void releaseDialog();
    // Leave whatever placement this view has, then hang its frame in `parent`'s attachment tree.
    void attach(View* parent);
    // Leave the parent and become an ordinary float where the dialog showed.
    void detach();
    // Fade the shade in while a dialog is attached and out once none is; animation.dialogs times it.
    void retargetModalShade();

    View& m_view;
    SceneRoots& m_roots;
    StateEvents& m_events;
    SeatFocus& m_seat;
    ViewRegistry& m_views;
    ScratchpadManager& m_scratchpads;
    Overview& m_overview;
    FocusManager& m_focus;

    // The last child of the frame, so attached dialogs draw above everything else of this window.
    wlr_scene_tree* m_tree = nullptr;
    // Shades this window while a dialog is attached: above its content and borders, below the attachment tree.
    wlr_scene_rect* m_modalShade = nullptr;
    // 0 to 1 of animation.dialogs.dim.
    AnimatedValue m_modalShadeAlpha{0.0};
    wlr_xdg_dialog_v1* m_dialog = nullptr;
    View* m_parent = nullptr;
    std::vector<View*> m_children;
    wl_listener m_dialogSetModal{};
    wl_listener m_dialogDestroy{};
  };

} // namespace umbriel
