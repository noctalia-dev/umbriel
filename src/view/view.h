#pragma once

#include "core/animatable.h"
#include "scene/node.h"
#include "view/alone_effects.h"
#include "view/background_tick.h"
#include "view/displaced_home.h"
#include "view/drag_presentation.h"
#include "view/effect_bindings.h"
#include "view/floating_geometry.h"
#include "view/floating_region.h"
#include "view/floating_size.h"
#include "view/focus_chrome.h"
#include "view/foreign_toplevel.h"
#include "view/fullscreen_state.h"
#include "view/lifecycle_fade.h"
#include "view/maximize_state.h"
#include "view/minimize_state.h"
#include "view/opening_configure.h"
#include "view/opening_placement.h"
#include "view/opening_rules.h"
#include "view/rule_effects.h"
#include "view/scene_stacking.h"
#include "view/shell_role.h"
#include "view/surface_content.h"
#include "view/view_attachment.h"
#include "view/view_blur.h"
#include "view/view_capture.h"
#include "view/view_chrome.h"
#include "view/view_icon.h"
#include "view/view_motion.h"
#include "view/view_opacity.h"
#include "view/window_activation.h"
#include "view/window_placement.h"
#include "view/window_presentation.h"
#include "view/window_rules.h"
#include "view/window_snapshots.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_surface;
struct wlr_xdg_toplevel;

namespace umbriel {

  class DesktopOutput;
  class Workspace;
  class XwaylandWindow;
  enum class LayoutAttachOrigin;
  struct ViewServices;

  // One managed window: its identity, whether it is mapped, and the workspace it is on. Everything else about it
  // belongs to a part, which owns its own state and is reached through the accessors below.
  class View : public SceneNode, public Animatable {
  public:
    View(const ViewServices& services, wlr_xdg_toplevel* toplevel);
    View(const ViewServices& services, XwaylandWindow& window);
    ~View() override;

    View(const View&) = delete;
    View& operator=(const View&) = delete;

    // The toplevel view owning `surface` after walking xdg popup parents, or
    // nullptr when the surface is not under a view (layer surfaces, cursors).
    static View* fromSurface(wlr_surface* surface);

    // The shell's side of the window: who the client says it is, what it asks for and what it was configured to.
    ShellRole& role() { return *m_role; }
    const ShellRole& role() const { return *m_role; }

    // Where it is placed and how large it is
    FloatingGeometry& floatingGeometry() { return m_floatingGeometry; }
    const FloatingGeometry& floatingGeometry() const { return m_floatingGeometry; }
    FloatingRegion& region() { return m_region; }
    const FloatingRegion& region() const { return m_region; }
    FloatingSize& floatingSize() { return m_floatingSize; }
    const FloatingSize& floatingSize() const { return m_floatingSize; }
    WindowPlacement& placement() { return m_placement; }
    const WindowPlacement& placement() const { return m_placement; }
    FullscreenState& fullscreen() { return m_fullscreen; }
    const FullscreenState& fullscreen() const { return m_fullscreen; }
    MaximizeState& maximize() { return m_maximize; }
    const MaximizeState& maximize() const { return m_maximize; }
    MinimizeState& minimize() { return m_minimize; }
    const MinimizeState& minimize() const { return m_minimize; }
    WindowActivation& activation() { return m_activation; }
    const WindowActivation& activation() const { return m_activation; }
    ViewAttachment& attachment() { return m_attachment; }
    const ViewAttachment& attachment() const { return m_attachment; }

    // What its rules and its launcher decide
    WindowRules& rules() { return m_rules; }
    const WindowRules& rules() const { return m_rules; }
    RuleEffects& ruleEffects() { return m_ruleEffects; }
    const RuleEffects& ruleEffects() const { return m_ruleEffects; }
    AloneEffects& alone() { return m_alone; }
    const AloneEffects& alone() const { return m_alone; }
    OpeningPlacement& opening() { return m_opening; }
    const OpeningPlacement& opening() const { return m_opening; }
    OpeningRules& openingRules() { return m_openingRules; }
    const OpeningRules& openingRules() const { return m_openingRules; }

    // What is drawn
    ViewMotion& motion() { return m_motion; }
    const ViewMotion& motion() const { return m_motion; }
    WindowPresentation& presentation() { return m_presentation; }
    const WindowPresentation& presentation() const { return m_presentation; }
    LifecycleFade& fade() { return m_fade; }
    const LifecycleFade& fade() const { return m_fade; }
    EffectBindings& effectBindings() { return m_effectBindings; }
    const EffectBindings& effectBindings() const { return m_effectBindings; }
    DragPresentation& drag() { return m_drag; }
    const DragPresentation& drag() const { return m_drag; }
    SceneStacking& stacking() { return m_stacking; }
    const SceneStacking& stacking() const { return m_stacking; }
    ViewChrome& chrome() { return m_chrome; }
    const ViewChrome& chrome() const { return m_chrome; }
    FocusChrome& focusChrome() { return m_focusChrome; }
    const FocusChrome& focusChrome() const { return m_focusChrome; }
    ViewBlur& blur() { return m_blur; }
    const ViewBlur& blur() const { return m_blur; }
    ViewOpacity& opacity() { return m_opacity; }
    const ViewOpacity& opacity() const { return m_opacity; }
    WindowSnapshots& snapshots() { return m_snapshots; }
    const WindowSnapshots& snapshots() const { return m_snapshots; }

    // What others read from it
    ViewIcon& icon() { return m_icon; }
    const ViewIcon& icon() const { return m_icon; }
    SurfaceContent& content() { return m_content; }
    const SurfaceContent& content() const { return m_content; }
    ViewCapture& capture() { return *m_capture; }
    const ViewCapture& capture() const { return *m_capture; }
    ForeignToplevel& foreign() { return m_foreign; }
    const ForeignToplevel& foreign() const { return m_foreign; }
    BackgroundTick& backgroundTick() { return m_backgroundTick; }

    // The window's frame: it carries the position, parent, stacking order, and visibility of the whole window. Its
    // content tree (surfaces, borders, backdrop, blur, and animation effects) sits at (0, 0) inside it, above the
    // shadow.
    wlr_scene_tree* sceneTree() const { return m_sceneTree; }
    wlr_scene_tree* contentTree() const { return m_contentTree; }
    // The node holding the root surface and its subsurfaces, without popups. Null while it draws none.
    wlr_scene_node* surfaceNode() const;

    bool mapped() const { return m_mapped; }
    bool everMapped() const { return m_hasEverMapped; }
    const std::optional<std::string>& xdgTag() const { return m_xdgTag; }
    void setXdgTag(std::string_view tag);
    void handleMap();
    void handleUnmap(bool animateClose = true);
    // The client committed. `reconfigureOpening` replaces the opening configure of a window that has not mapped, after
    // a request that changes it.
    void handleCommit(bool reconfigureOpening = false);
    void handleSetParent();
    void handleSetTitle();
    void handleSetAppId();
    // The shell role is gone: tears the view down and removes it from the server, which deletes it.
    void roleDestroyed();

    // Attachments share their placement root's workspace, output, visibility and pinned state.
    Workspace* workspace() const;
    bool onActiveWorkspace() const;
    // The same without the attachment: null, and shown, while this window is attached to another.
    Workspace* ownWorkspace() const { return m_workspace; }
    bool ownWorkspaceShown() const { return m_onActiveWorkspace; }
    // The output currently presenting this view. Unassigned views follow the
    // preferred output until they are attached to a workspace.
    DesktopOutput* currentOutput() const;
    void setWorkspace(Workspace* workspace, bool attachToLayout = true);
    void setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    // A move the user asked for: the view belongs where it lands, and any displaced home is dropped.
    void moveToWorkspace(Workspace* workspace, bool attachToLayout = true);
    void moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    void detachWorkspace();
    // Follows the workspace a pinned window is carried to, without the placement a move implies.
    void adoptWorkspace(Workspace& workspace) { m_workspace = &workspace; }
    void setOnActiveWorkspace(bool active);
    // Lays the workspace out again after a fact its placement depends on changed.
    void placementFactsChanged() const;
    // Set while the output this window belongs to is gone.
    const std::optional<DisplacedHome>& displacedHome() const { return m_displacedHome; }
    void markDisplaced(DisplacedHome home) { m_displacedHome = std::move(home); }
    void clearDisplaced() { m_displacedHome.reset(); }
    // Scratchpad membership: selects the scratchpad border palette and animation event, and matches is_scratchpad.
    bool inScratchpad() const { return m_inScratchpad; }
    void setInScratchpad(bool scratchpad);

    // A member of a tabbed column other than the one it shows. It keeps its layout slot and stays mapped and configured
    // at that size, but its frame stays disabled whatever else asks to enable it.
    void setTabHidden(bool hidden);
    bool tabHidden() const { return m_tabHidden; }
    // A tile under the workspace's covering tile in Dwindle or Master. It stays drawn underneath, but IPC reports it
    // not visible and overview keyboard navigation skips it.
    void setLayoutCovered(bool covered);
    bool layoutCovered() const { return m_layoutCovered; }
    // True while nothing may show the frame: a tiled opener waiting for the arrange that places it, a hidden tab, or a
    // minimized window.
    bool presentationSuppressed() const;
    // True while a live drag presentation decides the view's visibility. A workspace
    // must not show or hide a view this returns true for.
    bool dragPresentationOwnsVisibility() const;
    // Enable/disable the view's frame, and its shadow when a tile has lent it to the workspace.
    void setNodeEnabled(bool enabled);
    // True while the shared scene draws the window: its frame and every ancestor are enabled.
    bool presented() const;
    // Suspends a mapped window that is neither presented nor drawn off the scene, and resumes it otherwise. Callers
    // schedule it through ClientFrames::scheduleSuspensionSync.
    void syncSuspendedState();

    // The app id or title taskbars and the overview show changed.
    void updateForeignIdentity();

    // Advances this view's animations; returns true while any is still running.
    AnimationPhase animationPhase() const override { return AnimationPhase::Views; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const DesktopOutput* output) const override;
    // Kick the owning output so an animation started outside a frame gets ticked.
    void scheduleFrame();
    // Push the current output's scale to every surface of this toplevel (fractional-scale + preferred buffer scale,
    // popups included). Scale-aware clients size and map pointer coordinates by this, so it must follow the view across
    // outputs and track scale changes.
    void notifyOutputScale();
    void refreshConfigChrome();
    // Something that can block captures of this window changed.
    void refreshCaptureProtection();

  private:
    View(const ViewServices& services, std::unique_ptr<ShellRole> role);
    // The app id or title changed. `settles` is true when it is what the opening rules wait for.
    void identityChanged(bool settles);

    const ViewServices& m_services;
    std::unique_ptr<ShellRole> m_role;
    wlr_scene_tree* m_sceneTree = nullptr;
    wlr_scene_tree* m_contentTree = nullptr;

    WindowRules m_rules;
    RuleEffects m_ruleEffects;
    AloneEffects m_alone;
    OpeningPlacement m_opening;
    OpeningRules m_openingRules;
    FloatingGeometry m_floatingGeometry;
    FloatingSize m_floatingSize;
    FloatingRegion m_region;
    WindowPlacement m_placement;
    FullscreenState m_fullscreen;
    MaximizeState m_maximize;
    MinimizeState m_minimize;
    ViewMotion m_motion;
    WindowPresentation m_presentation;
    LifecycleFade m_fade;
    EffectBindings m_effectBindings;
    DragPresentation m_drag;
    SceneStacking m_stacking;
    ViewChrome m_chrome;
    FocusChrome m_focusChrome;
    ViewBlur m_blur;
    ViewOpacity m_opacity;
    ViewAttachment m_attachment;
    WindowActivation m_activation;
    ViewIcon m_icon;
    ForeignToplevel m_foreign;
    SurfaceContent m_content;
    WindowSnapshots m_snapshots;
    OpeningConfigure m_openingConfigure;
    BackgroundTick m_backgroundTick;
    std::unique_ptr<ViewCapture> m_capture;

    Workspace* m_workspace = nullptr;
    std::optional<DisplacedHome> m_displacedHome;
    std::optional<std::string> m_xdgTag;
    bool m_mapped = false;
    bool m_hasEverMapped = false;
    bool m_onActiveWorkspace = false;
    bool m_inScratchpad = false;
    bool m_tabHidden = false;
    bool m_layoutCovered = false;
    // The content size IPC last reported.
    SurfaceSize m_reportedSize;
  };

} // namespace umbriel
