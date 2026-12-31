#include "view/view.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "core/state_events.h"
#include "core/tracy.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/node.h"
#include "scene/scene_roots.h"
#include "scene/surface_colors.h"
#include "view/activation.h"
#include "view/capture_protection.h"
#include "view/client_frames.h"
#include "view/foreign_toplevel.h"
#include "view/idle_inhibitors.h"
#include "view/pointer_hold.h"
#include "view/rule_destination.h"
#include "view/surface_content.h"
#include "view/view_capture.h"
#include "view/view_services.h"
#include "view/xdg_role.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#endif
#include "wlr.h"
#include "workspace/displaced_workspace.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"

#include <array>
#include <cassert>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");

    OpeningDestinations openingDestinations(const ViewServices& services) {
      return {
          .outputs = services.scene.outputs,
          .workspaces = services.desktop.workspaces,
          .scratchpads = services.desktop.scratchpads,
          .displacement = services.displacement,
      };
    }
  } // namespace

  View::View(const ViewServices& services, wlr_xdg_toplevel* toplevel)
      : View(
            services,
            std::make_unique<XdgRole>(
                *this, services.session.events, services.frames, services.pointer.grab,
                services.protocols.securityContext, toplevel
            )
        ) {}

#if UMBRIEL_HAS_XWAYLAND
  View::View(const ViewServices& services, XwaylandWindow& window)
      : View(
            services,
            std::make_unique<XwaylandRole>(
                *this, services.session.events, services.focus, services.desktop.overview, services.pointer.grab, window
            )
        ) {}
#endif

  View::View(const ViewServices& services, std::unique_ptr<ShellRole> role)
      : SceneNode(SceneNodeKind::View), m_services(services), m_role(std::move(role)),
        m_rules(*this, services.session.state, services.captures),
        m_ruleEffects(
            *this, services.scene.outputs, services.scene.clock, services.desktop.overview, services.frames,
            services.hooks.shortcutsInhibitChanged
        ),
        m_alone(*this),
        m_opening(*this, openingDestinations(services), services.session.state, services.protocols.loop),
        m_openingRules(
            *this, openingDestinations(services), services.session.state, services.desktop.overview, services.focus,
            services.pointer.dragCarries
        ),
        m_floatingGeometry(
            *this, services.scene.outputs, services.desktop.scratchpads, services.desktop.overview, services.hitTest,
            services.hold
        ),
        m_floatingSize(*this, services.hold), m_region(*this, services.session.events, services.hold),
        m_placement(
            *this, services.scene, services.session.events, services.desktop.overview, services.focus, services.hold
        ),
        m_fullscreen(
            *this, services.scene.outputs, services.desktop.workspaces, services.desktop.overview, services.focus,
            services.pointer.hover
        ),
        m_maximize(*this, services.protocols.loop),
        m_minimize(
            *this, services.session, services.desktop.overview, services.focus, services.hold, services.pointer.hover
        ),
        m_motion(*this, services.session.events, services.desktop.overview, services.hold),
        m_presentation(*this, services.desktop.overview, services.hold), m_fade(*this, services.scene.effects),
        m_effectBindings(
            *this, services.scene.clock, services.scene.effects, services.session.events, services.protocols.loop,
            services.hooks.resolveEffect
        ),
        m_drag(*this, services.scene.roots, services.scene.clock, services.scene.effects, services.hold),
        m_stacking(*this, services.scene.roots, services.desktop.views, services.hold),
        m_chrome(*this, services.scene.effects, services.session.events),
        m_focusChrome(*this, services.scene.clock, services.scene.effects),
        m_blur(*this, services.scene.effects, services.backgroundEffects),
        m_opacity(*this, services.scene.clock, services.desktop.overview),
        m_attachment(
            *this, services.session.events, services.desktop.views, services.desktop.scratchpads,
            services.desktop.overview, services.focus
        ),
        m_activation(
            *this, services.session.seat, services.session.events, services.focus, services.desktop.overview,
            services.pointer.warpTo
        ),
        m_icon(*this, services.desktop.overview, services.icons),
        m_foreign(
            *this, services.scene.outputs, services.protocols.foreignToplevels, services.protocols.extForeignToplevels
        ),
        m_content(*this, services.session.events, services.protocols.contentTypes),
        m_snapshots(
            *this, services.scene.closeSnapshots, services.session.state, services.desktop.scratchpads,
            services.desktop.overview, services.colors
        ),
        m_openingConfigure(*this, openingDestinations(services), services.pointer.dragCarries) {
    m_services.scene.clock.add(this);
    m_role->connectSurface();

    m_sceneTree = wlr_scene_tree_create(m_services.scene.roots.tree(SceneRoot::Windows));
    (void)umbrielfx_scene_node_set_capture_excluded(&m_sceneTree->node, false);
    m_chrome.createNodes();
    m_contentTree = m_role->createTree(m_sceneTree);
    // Both carry the tag: popups and constraints find the view through the role's `data`, layer walks through the
    // frame.
    m_sceneTree->node.data = sceneNodeData(this);
    m_contentTree->node.data = sceneNodeData(this);
    wlr_scene_node_set_enabled(&m_sceneTree->node, false);
    m_presentation.size().createBackdrop(m_contentTree);
    m_attachment.createTree();

    m_capture = std::make_unique<ViewCapture>(*this, m_services.colors);
    m_role->setTree(m_contentTree);
    notifyOutputScale();

    // The surface watcher must run before the general commit handler so a
    // newly committed content type participates in initial window rules.
    m_content.watchTree(m_role->surface());
    m_role->connect();

    m_foreign.announce();
    m_services.session.events.changed(StateEvent::Windows);
  }

  View::~View() {
    m_opening.clear(true, true);
    m_services.scene.clock.remove(this);
    m_effectBindings.effects().detach();
    m_content.clear();
    m_attachment.release();
    setWorkspace(nullptr);
    m_services.displacement.windowSettled(*this);
    m_role->unlink();
    m_foreign.withdraw();
    m_capture->close();
    m_chrome.destroyNodes();
    wlr_scene_node_destroy(&m_sceneTree->node);
    // Parts still ask for their nodes while they are destroyed.
    m_sceneTree = nullptr;
    m_contentTree = nullptr;
  }

  void View::roleDestroyed() {
    m_fade.cancel();
    m_motion.cancel();
    m_foreign.withdraw();
    m_capture->close();
    m_content.clear();
    m_role->unlink();
    m_sceneTree->node.data = nullptr;
    m_contentTree->node.data = nullptr;
    m_services.hooks.roleDestroyed(*this);
  }

  wlr_scene_node* View::surfaceNode() const { return surfaceTreeNode(m_contentTree, m_role->surface()); }

  void View::setXdgTag(std::string_view tag) {
    if (m_xdgTag == tag) {
      return;
    }
    m_xdgTag = std::string(tag);
    m_services.session.events.changed(StateEvent::Windows);
    if (m_mapped) {
      m_ruleEffects.apply();
    }
  }

  void View::refreshCaptureProtection() { m_services.captureProtection.refresh(*this); }

  Workspace* View::workspace() const { return m_attachment.root()->m_workspace; }

  bool View::onActiveWorkspace() const { return m_attachment.root()->m_onActiveWorkspace; }

  bool View::presentationSuppressed() const {
    return m_fade.tiledOpeningDeferred() || m_tabHidden || m_minimize.minimized();
  }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout) {
    moveToWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    const bool wasDisplaced = m_services.displacement.windowSettled(*this);
    setWorkspace(workspace, attachToLayout, origin);
    if (wasDisplaced) {
      m_services.displacement.scheduleRestore();
    }
  }

  void View::leaveWorkspace() {
    m_services.displacement.windowSettled(*this);
    setWorkspace(nullptr, false);
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout) {
    setWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    assert(!m_attachment.attached());
    const ScratchpadManager& scratchpad = m_services.desktop.scratchpads;
    if (workspace != nullptr
        && scratchpad.contains(this)
        && workspace != scratchpad.pads().workspaceOf(scratchpad.nameFor(this))) {
      return;
    }
    // Only ScratchpadManager puts a window into a scratchpad's workspace, after recording its membership.
    assert(workspace == nullptr || !workspace->scratchpad() || (m_services.desktop.scratchpads.contains(this)));
    // A pinned window belongs to its output and always joins that output's active workspace. Reconciliation may still
    // name a workspace it is deactivating as the group's active one; only a workspace that is really active qualifies.
    if (m_placement.ownPinned() && workspace != nullptr && !workspace->active() && workspace->group() != nullptr) {
      if (Workspace* active = workspace->group()->active(); active != nullptr && active->active()) {
        workspace = active;
      }
    }
    if (!m_placement.ownPinned() && workspace != nullptr && workspace->home().origin()) {
      m_services.displacement.windowTookRefuge(*this, workspace->home().origin());
    }
    if (m_workspace == workspace) {
      return;
    }
    m_drag.resetResizePhysics();
    if (workspace == nullptr || workspace->layoutMode() != LayoutMode::Stacking) {
      m_region.forget();
    }
    DesktopOutput* previousOutput =
        m_workspace != nullptr && m_workspace->group() != nullptr ? m_workspace->group()->output() : nullptr;
    if (m_workspace != nullptr) {
      Workspace* previous = m_workspace;
      const bool sameGroup = workspace != nullptr && workspace->group() == previous->group();
      m_alone.releaseColumnWide();
      m_workspace = nullptr;
      // Keep an empty destination alive until this view has been attached.
      // addView() reconciles the group after the transfer is complete.
      previous->removeView(this, !sameGroup);
    }
    m_workspace = workspace;
    if (m_workspace != nullptr) {
      m_workspace->addView(this, attachToLayout, origin);
    } else {
      // A pinned view normally hangs below an output-owned clipping root. Park its frame on the server-owned pinned
      // root before the last output is destroyed, then addView() can rehome it when an output returns. Leaving it under
      // the dying output frees nodes that the live View still owns.
      if (m_placement.ownPinned()) {
        m_stacking.setParent(m_services.scene.roots.tree(SceneRoot::Pinned));
      }
      setOnActiveWorkspace(true);
      m_ruleEffects.refreshState();
    }
    notifyOutputScale();
    if (m_mapped && !m_placement.tiled() && m_workspace != nullptr) {
      m_floatingGeometry.applyDefaults();
    }
    if (m_mapped) {
      if (m_workspace != nullptr) {
        m_foreign.enterOutput();
      } else {
        // An unassigned view has no output to advertise. In particular, the preferred output may be the one currently
        // being destroyed, and foreign-toplevel output membership installs a bind listener that must be gone before
        // wlr_output_finish completes.
        m_foreign.setOutput(nullptr);
      }
    }
    if (m_mapped) {
      m_services.session.events.changed(StateEvent::Windows);
      m_minimize.syncEligibility();
      if (previousOutput != nullptr) {
        previousOutput->presentationChanged();
      }
      if (m_workspace != nullptr && m_workspace->group() != nullptr) {
        DesktopOutput* output = m_workspace->group()->output();
        output->presentationChanged();
      }
    }
    if (Overview& overview = m_services.desktop.overview; overview.active()) {
      overview.onViewWorkspaceChanged(this);
    }
  }

  void View::detachWorkspace() {
    m_workspace = nullptr;
    if (!m_hasEverMapped && m_opening.pending()) {
      m_opening.clear(true, true);
    }
    m_fade.forgetInset();
    setOnActiveWorkspace(true);
  }

  void View::setOnActiveWorkspace(bool active) {
    if (m_placement.ownPinned()) {
      return;
    }
    if (m_onActiveWorkspace == active) {
      return;
    }
    m_onActiveWorkspace = active;
    if (!active) {
      m_drag.resetResizePhysics();
      // The deferral only protects visible displaced pixels. A view parked under
      // the shared drag tree cannot travel or hide with its workspace, so land it
      // before the workspace stops presenting it.
      m_drag.flushRehome();
    }
    // A hidden tab or a minimized window stays hidden when its workspace comes back.
    // A window the drag tree presents belongs to it, not to the workspace it was
    // carried out of, so leave its node and shadow exactly as the drag set them.
    const bool shown = active && m_mapped && !m_tabHidden && !m_minimize.minimized();
    if (!dragPresentationOwnsVisibility()) {
      wlr_scene_node_set_enabled(&m_sceneTree->node, shown);
      m_chrome.decoration().setShadowEnabled(shown);
    }
    m_services.frames.scheduleSuspensionSync();
    if (!m_mapped) {
      return;
    }
    // The IPC window listing reports visibility.
    m_services.session.events.changed(StateEvent::Windows);
    if (active) {
      m_foreign.enterOutput();
    } else {
      // DesktopOutput membership tracks the physical monitor, not the active workspace: a window on another workspace
      // is still on its output. Leaving the output here would make foreign-toplevel clients drop the window from their
      // task lists. Workspace-less overlays leave here, then their owner can explicitly advertise a retained output
      // assignment.
      if (m_workspace == nullptr) {
        m_foreign.setOutput(nullptr);
      }
      m_activation.set(false);
      m_focusChrome.setFocused(false);
    }
    if (DesktopOutput* output = currentOutput()) {
      output->colorChanged();
    }
  }

  void View::setTabHidden(bool hidden) {
    if (m_tabHidden == hidden) {
      return;
    }
    m_tabHidden = hidden;
    // A revealed tab shows exactly when its workspace does.
    setNodeEnabled(!hidden && m_mapped && m_onActiveWorkspace);
    if (Overview& overview = m_services.desktop.overview; overview.active()) {
      overview.onViewPresentationChanged(this);
    }
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::setLayoutCovered(bool covered) {
    if (m_layoutCovered == covered) {
      return;
    }
    m_layoutCovered = covered;
    if (Overview& overview = m_services.desktop.overview; overview.active()) {
      overview.onViewPresentationChanged(this);
    }
    m_services.session.events.changed(StateEvent::Windows);
  }

  bool View::dragPresentationOwnsVisibility() const {
    // A dragged window carries its transient children into the drag tree, and the
    // ride outlives the grab until the spring settles, so both phases present the
    // subtree. Membership in the drag tree alone does not: a settled draw must be
    // free to follow its parent home.
    for (const View* view = this; view != nullptr; view = view->attachment().transientParent()) {
      if (view->drag().presented()) {
        return true;
      }
    }
    return false;
  }

  void View::cancelCenterResize() {
    if (m_floatingSize.sizeRequest().resizeMode() == FloatingResizeMode::Center && m_services.hold.resizes(this)) {
      m_services.pointer.cancelGrab();
    }
  }

  void View::setNodeEnabled(bool enabled) {
    // A minimize fade keeps the node drawn until it lands.
    enabled = enabled && (!presentationSuppressed() || m_fade.minimizeFading());
    wlr_scene_node_set_enabled(&m_sceneTree->node, enabled);
    m_chrome.decoration().setShadowEnabled(enabled);
    m_services.idle.refresh();
    m_services.frames.scheduleSuspensionSync();
  }

  void View::setInScratchpad(bool scratchpad) {
    if (m_inScratchpad == scratchpad) {
      return;
    }
    m_inScratchpad = scratchpad;
    m_focusChrome.setFocused(m_focusChrome.focused());
    m_ruleEffects.refreshState();
  }

  void View::scheduleFrame() {
    if (DesktopOutput* output = currentOutput()) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  DesktopOutput* View::currentOutput() const {
    if (m_attachment.parent() != nullptr) {
      return m_attachment.parent()->currentOutput();
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      return m_workspace->group()->output();
    }
    if (DesktopOutput* output = m_services.desktop.scratchpads.outputFor(this)) {
      return output;
    }
    // Other floating views with no workspace use their scene coordinates.
    if (m_sceneTree != nullptr) {
      wlr_output* wlrOut = wlr_output_layout_output_at(
          m_services.scene.outputs.layout(), m_motion.layoutX() + (m_role->currentSize().width / 2),
          m_motion.layoutY() + (m_role->currentSize().height / 2)
      );
      if (wlrOut != nullptr) {
        return DesktopOutput::from(wlrOut);
      }
    }
    return m_services.scene.outputs.preferred();
  }

  void View::notifyOutputScale() {
    DesktopOutput* output = currentOutput();
    if (output == nullptr || m_role->surface() == nullptr) {
      return;
    }
    m_capture->syncScale();
    m_role->forEachSurface(&DesktopOutput::notifySurfaceScaleIter, output);
    m_role->forEachPopupSurface(&DesktopOutput::notifySurfaceScaleIter, output);
    // Chrome that renders text follows the scale too.
    m_chrome.layoutAttachment(m_chrome.contentWidth(), m_chrome.contentHeight());
  }

  View* View::fromSurface(wlr_surface* surface) {
    // Both roles point their `data` at the view's content tree, which carries the view's tag.
    const auto viewFromContentTree = [](void* data) -> View* {
      auto* tree = static_cast<wlr_scene_tree*>(data);
      if (tree == nullptr) {
        return nullptr;
      }
      SceneNode* node = sceneNodeFrom(tree->node.data);
      if (node == nullptr || node->kind != SceneNodeKind::View) {
        return nullptr;
      }
      return static_cast<View*>(node);
    };
    wlr_surface* walk = surface;
    while (walk != nullptr) {
      if (wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(walk)) {
        return viewFromContentTree(toplevel->base->data);
      }
#if UMBRIEL_HAS_XWAYLAND
      // Override-redirect X11 windows carry no content tree and resolve to no view.
      if (wlr_xwayland_surface* xsurface = wlr_xwayland_surface_try_from_wlr_surface(walk)) {
        return viewFromContentTree(xsurface->data);
      }
#endif
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent;
        continue;
      }
      break;
    }
    return nullptr;
  }

  bool View::presented() const {
    int x = 0;
    int y = 0;
    return wlr_scene_node_coords(&m_sceneTree->node, &x, &y);
  }

  void View::syncSuspendedState() {
    // A tiled opener waits hidden only until the arrange that places it, so it is about to show, not hidden.
    if (!m_mapped || m_fade.tiledOpeningDeferred()) {
      return;
    }
    m_role->setSuspended(!presented() && !m_services.frames.rendersOffscreen(*this));
  }

  void View::refreshConfigChrome() {
    m_chrome.reloadConfig();
    // Temporary unfocus would consume pool selections during an unrelated reload.
    m_focusChrome.setFocused(m_focusChrome.focused());
    m_chrome.updateBorderGeometry();
    m_chrome.applyCornerRadius();
    m_ruleEffects.apply();
    if (m_alone.stateChanged()) {
      placementFactsChanged();
    }
    m_chrome.updateShadow();
    m_presentation.size().reloadBackdropColor();
    m_attachment.syncModalShade();
  }

  void View::placementFactsChanged() const {
    if (m_workspace != nullptr) {
      m_workspace->markArrange();
    }
  }

  void View::handleSetParent() {
    refreshCaptureProtection();
#if UMBRIEL_HAS_XWAYLAND
    if (XwaylandRole* xwayland = m_role->xwayland()) {
      xwayland->updateUtilityOffset();
      m_services.focus.xwaylandHintsChanged(this);
    }
#endif
    if (m_mapped) {
      m_attachment.reconcile();
      // `match.is_dialog` follows the parent.
      m_ruleEffects.refreshState();
    }
    if (m_mapped && !m_attachment.attached()) {
      if (m_openingRules.inheritScratchpad(m_placement.tiled())) {
        m_floatingGeometry.place(m_rules.opening().rules.defaultPosition);
        m_presentation.sync();
      }
      m_stacking.raise();
    }
    // The IPC window listing reports the parent.
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::updateForeignIdentity() {
    m_services.desktop.overview.refreshAppIcons(this);
    m_foreign.syncIdentity();
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::identityChanged(bool settles) {
    updateForeignIdentity();
    if (m_workspace != nullptr) {
      m_workspace->tabLabelChanged(*this);
    }
    if (settles && !m_rules.opening().titleSettled) {
      m_rules.settleTitle();
      m_openingRules.applySettled();
    } else {
      m_ruleEffects.apply();
    }
    // A rule may opt this dialog, or the dialogs of this window, out of attaching.
    if (m_mapped) {
      m_attachment.reconcile();
      m_attachment.reconcileDialogs();
    }
  }

  void View::handleSetTitle() {
    m_chrome.syncSsdFrame();
    // A title the client set settles the opening rules even when it is empty: an empty title is matchable, an absent
    // one is not.
    identityChanged(m_role->title() != nullptr);
  }

  void View::handleSetAppId() {
    kLog.debug("app_id='{}'", m_role->appId() != nullptr ? m_role->appId() : "");
    // Disruptive rules wait for the title when any rule cares about it.
    identityChanged(!anyWindowRuleHasTitlePattern(config()));
    if (m_mapped) {
      if (DesktopOutput* output = currentOutput()) {
        output->colorChanged();
      }
    }
  }

  bool View::tickAnimations(double nowMsec) {
    bool active = m_presentation.tick(nowMsec);
    const LifecycleFade::Step fade = m_fade.tick(nowMsec);
    active = active || fade.active;
    const bool opacityChanged = m_opacity.tick(nowMsec);
    const bool blurChanged = m_blur.tick(nowMsec);
    if (opacityChanged || blurChanged) {
      m_opacity.refresh();
      active = active || m_opacity.fading() || m_blur.fading();
    }
    active = m_focusChrome.tick(nowMsec) || active;
    active = m_attachment.tickShade(nowMsec) || active;
    active = m_drag.tick(nowMsec) || active;
    if (fade.opened) {
      m_fade.releaseOpening(true);
      active = hasActiveAnimations() || active;
    }
    // The wait lands in the tick the spring settles (a later tick may never come),
    // or earlier while the overview needs the home tree. A displaced view always
    // animates on some output, so this backstop cannot starve.
    m_drag.closeReleaseWindow();
    if (m_drag.pendingHomeParent() != nullptr && (!m_drag.displaced() || m_services.desktop.overview.active())) {
      m_drag.flushRehome();
      if (m_workspace != nullptr && !m_placement.ownPinned()) {
        m_workspace->windowRehomed();
        if (m_mapped) {
          m_workspace->projection().sync(this);
        }
      }
    }
    m_effectBindings.sync();
    if (!active && m_mapped) {
      m_role->placementChanged();
    }
    return active;
  }

  bool View::hasActiveAnimations() const {
    return m_motion.animating()
        || m_presentation.sizeAnimating()
        || m_fade.value().animating()
        || m_focusChrome.animating()
        || m_opacity.fading()
        || m_blur.fading()
        || m_attachment.shadeFading()
        || m_drag.physics().active();
  }

  bool View::animatesOn(const DesktopOutput* output) const {
    // A dragged window's sheet draws on every output its box reaches.
    if (m_drag.physics().active() && m_drag.drawsOn(output)) {
      return true;
    }
    const Workspace* workspace = m_workspace;
    if (workspace != nullptr && workspace->group() != nullptr) {
      return workspace->group()->output() == output;
    }
    // Scratchpad views have no workspace; fall back to the output we are physically on.
    return currentOutput() == output;
  }

  void View::handleMap() {
    // An X11 window has no opening configure to claim at.
    m_services.activation.claimInheritedLauncherOrigin(*this);
    m_hasEverMapped = true;
    // The XDG map signal is emitted before the root surface commit signal.
    // Refresh only the root cache here, then let each descendant's own commit
    // keep its cached double-buffered state authoritative.
    m_content.sync(m_role->surface());
    m_icon.applyPending();
#if UMBRIEL_HAS_XWAYLAND
    XwaylandRole* xwayland = m_role->xwayland();
    const bool utility = xwayland != nullptr && m_attachment.wantsAttach();
    if (xwayland != nullptr) {
      xwayland->updateUtilityOffset();
      if (utility && m_attachment.shellParent() == nullptr) {
        xwayland->placeAtClientPosition();
      }
      // X11 has no initial-commit handshake: send the opening configure now. The first buffer is presented through
      // WindowPresentation::contentBox() until the client redraws at the configured size. A tool already has its client
      // size.
      handleCommit(!utility);
    }
#else
    constexpr bool utility = false;
#endif
    const std::array<int, 2> configuredSize = m_openingConfigure.takeFloatingSize();
    m_rules.noteInitialTitle();
    m_mapped = true;
    // A remap can keep its hidden place, so no visibility change would schedule this.
    m_services.frames.scheduleSuspensionSync();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      m_workspace->group()->restoreLaunchWorkspace(*m_workspace);
    }
    m_effectBindings.windowMapped();
    m_fade.windowMapped();
    m_presentation.leaveTile();
    m_maximize.windowMapped();
    m_services.session.events.changed(StateEvent::Windows);
    // The workspace listing counts mapped windows.
    m_services.session.events.changed(StateEvent::Workspaces);
    const wlr_box mapGeo = m_role->geometry();
    m_presentation.size().setSize(mapGeo.width, mapGeo.height);
    m_placement.setOpening(m_opening.looksTiled());
    m_presentation.resetClip();

    const OpeningRules::Admission admission = m_openingRules.admit(utility, configuredSize);

    if (!utility && m_attachment.transientParent() != nullptr) {
      m_stacking.raise();
    }
    if (admission.dragged) {
      m_fade.show();
    } else if (m_onActiveWorkspace) {
      m_fade.open();
    }

    if (Overview& overview = m_services.desktop.overview; overview.active()) {
      overview.onViewMapped(this);
    }
    m_services.idle.refresh();
    if (DesktopOutput* output = currentOutput()) {
      output->colorChanged();
    }
    if (m_services.displacement.homeOf(*this) != nullptr) {
      // Snapshot peers retain their member ids while this view is unmapped.
      // Replay their shared structure now that this member is visible again.
      m_services.displacement.scheduleRestore();
    }
    // A window that maps without focus takes its shade at once; focus changes before now found it unmapped.
    m_focusChrome.retargetShade(false);
    // Opening rules resolve before default_floating and default_pinned move the window, so the state selectors may
    // pick a different set of dynamic effects than the ones applied above.
    m_ruleEffects.apply();
    m_minimize.syncEligibility();
    if (admission.dragged) {
      m_services.pointer.carriedWindowMapped(*this, admission.restoreTiled);
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      // A remap can retain membership in an empty workspace without going through addView().
      m_workspace->group()->reconcileDynamic();
    }
#if UMBRIEL_HAS_XWAYLAND
    // Qt can map its tools before the window that owns them.
    if (xwayland != nullptr) {
      wlr_xwayland_surface* child = nullptr;
      wl_list_for_each(child, &xwayland->xsurface()->children, parent_link) {
        if (View* view = fromSurface(child->surface); view != nullptr && view->mapped()) {
          view->attachment().reconcile();
        }
      }
    }
#endif
    // Warp once the map has placed the view: warping flushes the pending arrange. An attached dialog hands focus to its
    // placement root and does not warp, and a held button or drag keeps the pointer where the user has it.
    const wlr_seat* seat = m_services.session.seat.seat();
    if (admission.warpPointer
        && m_workspace != nullptr
        && m_workspace->focusedView() == this
        && m_services.hold.none()
        && seat->drag == nullptr
        && seat->pointer_state.button_count == 0) {
      m_services.pointer.warpTo(*this);
    }
  }

  void View::handleUnmap(bool animateClose) {
    // Resolve the pad before the attachment links below are released: an attached dialog reaches its pad through its
    // placement root, and unlinking drops that link.
    Workspace* snapshotWorkspace = m_workspace;
    if (snapshotWorkspace == nullptr) {
      snapshotWorkspace = m_services.desktop.scratchpads.workspaceFor(this);
    }
    m_services.pointer.carriedWindowUnmapped(*this);
    // Attachments leave before anything below hides or tears down this window's frame, which holds them.
    m_attachment.releaseChildren();
    if (m_attachment.attached()) {
      const bool heldInput = View::fromSurface(m_services.session.seat.surface()) == this;
      View* root = m_attachment.root();
      m_attachment.unlink(ViewAttachment::Coords::Presented);
      if (heldInput) {
        m_services.focus.focusView(root, FocusReason::Directional);
      }
    }
    const FocusManager::ClosingFocus closing = m_services.focus.prepareClose(*this);

    m_activation.setUrgent(false);
    m_maximize.windowUnmapped();
    m_floatingGeometry.setFullscreenRestoreBox(std::nullopt);
    // The close snapshot below captures a resize sheet as drawn, so the sheet resets after it.
    m_region.forget(true);
    m_fullscreen.windowUnmapped();
    if (m_placement.ownPinned()) {
      m_placement.dropPinned();
      if (m_workspace != nullptr) {
        m_stacking.setParent(m_workspace->viewLayer(false));
        setOnActiveWorkspace(m_workspace->active());
      }
    }
    m_services.desktop.scratchpads.remove(this);
    if (Overview& overview = m_services.desktop.overview; overview.active()) {
      overview.onViewUnmapped(this, animateClose);
    }
    // Replacement focus can hide the closing tab. Capture while its current visibility still decides eligibility.
    const CloseSnapshotId snapshot =
        animateClose ? m_snapshots.captureClosing(snapshotWorkspace) : kInvalidCloseSnapshot;
    // Where the live window stacks decides where its snapshot fades: a tile stays under the floating windows.
    const bool snapshotTiled =
        snapshotWorkspace != nullptr && m_sceneTree->node.parent == snapshotWorkspace->viewLayer(true);
    // After the close capture, so a minimized window closes unseen. The live node is not re-enabled: a remap shows the
    // window normally.
    m_minimize.windowUnmapped();
    if (m_workspace != nullptr) {
      m_workspace->windowUnmapping(*this);
    }
    m_services.focus.replaceClosing(*this, closing);
    // The closing snapshot must retain any in-flight opening shader first.
    m_effectBindings.releaseSurface();
    // The snapshot holds the frozen deformation; the live sheet ends here.
    m_drag.reset();
    // Land the resting tree so a later remap cannot reappear unclipped under the
    // drag tree. homeTree() is authoritative: the states above are already stripped.
    const bool needsRehome = m_drag.pendingHomeParent() != nullptr
        || m_sceneTree->node.parent == m_services.scene.roots.tree(SceneRoot::Drag);
    m_drag.cancelRehome();
    if (needsRehome) {
      m_stacking.setParent(m_stacking.homeTree());
    }
    // The window slots leave with the snapshot; a remap binds them again.
    m_effectBindings.releaseWindowSlots();
    m_fade.cancel();
    // The workspace owns the snapshot's visibility and its slide translation from here.
    if (snapshot != kInvalidCloseSnapshot && snapshotWorkspace != nullptr) {
      snapshotWorkspace->windowSnapshotted(snapshot, m_presentation.box(), snapshotTiled);
    }
    m_presentation.cancelSizeAnimation();
    m_motion.cancel();
    m_effectBindings.effects().detach();
    m_chrome.windowUnmapped();
    m_presentation.windowUnmapped();
    setNodeEnabled(false);
    if (m_role->currentFullscreen() || m_role->scheduledFullscreen()) {
      // Move out of the fullscreen layer back to the normal workspace/xdg tree.
      m_stacking.setParent(
          m_workspace ? m_workspace->viewLayer(m_placement.tiled()) : m_services.scene.roots.tree(SceneRoot::Windows)
      );
    }
    m_mapped = false;
    m_focusChrome.windowUnmapped();
    m_placement.keepFloating();
    if (m_workspace != nullptr) {
      m_workspace->floatingChanged(*this);
    }
    if (m_effectBindings.releaseSelections()) {
      m_services.hooks.effectsReleased();
    }
    m_opening.windowUnmapped();
    m_services.idle.refresh();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      DesktopOutput* output = m_workspace->group()->output();
      output->presentationChanged();
    }
    m_services.session.events.changed(StateEvent::Windows);
    m_services.session.events.changed(StateEvent::Workspaces);
    m_motion.windowUnmapped();
    if (m_workspace != nullptr) {
      m_workspace->windowUnmapped(*this, snapshot);
      m_services.focus.focusRevealedTile(*m_workspace, closing);
    }
    m_foreign.setOutput(nullptr);
    m_activation.set(false);
    // The click pair outlives the grab machinery, so drop it here; the grab
    // reset below covers any deferred or promoted press.
    m_services.pointer.windowUnmapped(*this);
    if (m_onActiveWorkspace) {
      m_services.pointer.hover.sceneChanged();
    }
    // Detaching a browser's last tab can unmap the origin while a different
    // toplevel is being carried by that same data drag.
    const View* carried = m_services.hold.toplevelDrag();
    if (!m_services.hold.none() && (carried == nullptr || carried == this)) {
      m_services.pointer.cancelGrab();
    }
    m_rules.endOpening();
    m_openingConfigure.windowUnmapped();
    m_openingRules.windowUnmapped();
    m_opacity.windowUnmapped();
    m_blur.windowUnmapped();
    m_ruleEffects.windowUnmapped();
    // An unmapped window keeps no layout state. The detach released its alone effect when the column survives it.
    m_alone.reset();
    m_floatingSize.clearRequest();
    m_floatingGeometry.windowUnmapped();
    m_placement.setSavedScrollingExtent({});
    m_role->windowUnmapped();
    if (m_services.displacement.homeOf(*this) != nullptr) {
      m_services.displacement.scheduleRestore();
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      // A client can keep its unmapped toplevel alive. Reconcile after its workspace and scene cleanup is complete.
      m_workspace->group()->reconcileDynamic();
    }
  }

  void View::handleCommit(bool reconfigureOpening) {
    UMBRIEL_ZONE("View::handleCommit");
    // Client transparency can change on any commit. An unmap commit reaches here after handleUnmap hid the backdrop.
    if (m_mapped) {
      m_presentation.syncFullscreenOpaque();
    }
    m_presentation.syncCaptureClip();
#if UMBRIEL_HAS_XWAYLAND
    if (XwaylandRole* xwayland = m_role->xwayland()) {
      xwayland->syncShape();
    }
#endif
    if (m_role->openingConfigurePending() || reconfigureOpening) {
      // The scratchpad must be known before the opening size is chosen (scratchpad/launcher_environment).
      m_services.activation.claimInheritedLauncherOrigin(*this);
      m_openingConfigure.send(reconfigureOpening);
    }
    m_floatingSize.commit();
    (void)m_presentation.settleTiledSizeRequest();
    if (m_mapped && m_workspace != nullptr) {
      m_workspace->clientCommitted();
    }
    m_chrome.applyCornerRadius();
    // Re-apply the owner's frame and clip after each client commit. A tiled commit is not a resize request: Chromium
    // can change its geometry without changing configure, but the layout still owns its box.
    if (m_mapped && m_placement.tiled() && m_workspace != nullptr && m_workspace->active()) {
      m_workspace->projection().sync(this);
    } else if (m_mapped && !m_placement.tiled()) {
      if (m_role->scheduledFullscreen() && m_onActiveWorkspace) {
        // Keep fullscreen placement authoritative; the xdg scene helper just
        // reset the surface offset for this commit.
        m_fullscreen.applyLayout();
      } else {
        m_floatingSize.syncResizePosition();
        m_floatingSize.adoptClientSize();
        // Enable + clip through the current presentation owner.
        m_presentation.sync();
      }
    } else {
      m_blur.update();
      m_chrome.updateShadow();
    }
    m_foreign.syncState();
    if (DesktopOutput* output = currentOutput()) {
      // An output counts a view as fullscreen until its client commits the exit, so that commit changes the VRR policy.
      if (m_fullscreen.committed() != m_role->currentFullscreen()) {
        output->presentationChanged();
      } else {
        output->colorChanged();
      }
    }
    // The commit that leaves fullscreen uncovers top-layer surfaces, so an exclusive one takes the seat back.
    if (m_fullscreen.committed() && !m_role->currentFullscreen() && m_mapped) {
      if (LayerSurface* layer = m_services.desktop.layers.exclusiveKeyboard()) {
        layer->focus();
      }
    }
    m_fullscreen.noteCommitted(m_role->currentFullscreen());
    if (m_mapped) {
      m_maximize.commitApplied();
    }
    // Parent trees can move the window without a ViewMotion::setScenePosition; keep the X server's idea of it current.
    if (m_mapped) {
      m_role->placementChanged();
    }
    const wlr_box content = m_presentation.contentBox();
    if (content.width != m_reportedSize.width || content.height != m_reportedSize.height) {
      m_reportedSize = {.width = content.width, .height = content.height};
      if (m_mapped) {
        m_services.session.events.changed(StateEvent::Windows);
      }
    }
    m_services.session.events.changed(StateEvent::WindowCommitted);
  }

} // namespace umbriel
