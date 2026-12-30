#include "config/config.h"
#include "input/seat.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/presentation_coords.h"
#include "server/server.h"
#include "view/view.h"
// clang-format off
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland_extents.h"

namespace umbriel {

  View* View::placementRoot() {
    View* root = this;
    while (root->m_attachedTo != nullptr) {
      root = root->m_attachedTo;
    }
    return root;
  }

  const View* View::placementRoot() const {
    const View* root = this;
    while (root->m_attachedTo != nullptr) {
      root = root->m_attachedTo;
    }
    return root;
  }

  View* View::inputDelegate() {
    View* delegate = attachedUtility() ? this : placementRoot();
    while (delegate->blocked()) {
      delegate = delegate->m_attachments.back();
    }
    return delegate;
  }

  void View::setDialog(wlr_xdg_dialog_v1* dialog) {
    releaseDialog();
    m_dialog = dialog;
    m_dialogSetModal.notify = onDialogSetModal;
    wl_signal_add(&dialog->events.set_modal, &m_dialogSetModal);
    m_dialogDestroy.notify = onDialogDestroy;
    wl_signal_add(&dialog->events.destroy, &m_dialogDestroy);
    reconcileAttachment();
  }

  void View::releaseDialog() {
    if (m_dialog == nullptr) {
      return;
    }
    wl_list_remove(&m_dialogSetModal.link);
    wl_list_remove(&m_dialogDestroy.link);
    m_dialog = nullptr;
  }

  void View::onDialogSetModal(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_dialogSetModal);
    self->reconcileAttachment();
  }

  void View::onDialogDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_dialogDestroy);
    // Destroying the object takes its modality back.
    self->releaseDialog();
    self->reconcileAttachment();
  }

  bool View::wantsAttach() {
    View* parent = shellParent();
    if (xwayland()) {
      // A tool can map before its owner. Keep its client geometry until the owner maps.
      if (!positionedXwaylandUtility()) {
        return false;
      }
    } else {
      if (!config().general.attachModalDialogs || parent == nullptr || parent->m_toplevel == nullptr) {
        return false;
      }
      const bool modal = m_dialog != nullptr && m_dialog->modal;
      // A cross-client xdg-foreign parent is how a portal parents its dialogs.
      if (!modal
          && wl_resource_get_client(m_toplevel->resource) == wl_resource_get_client(parent->m_toplevel->resource)) {
        return false;
      }
    }
    for (const View* ancestor = parent; ancestor != nullptr; ancestor = ancestor->m_attachedTo) {
      if (ancestor == this) {
        return false;
      }
    }
    // The child's rule wins over a rule written for the application that owns it.
    std::optional<bool> rule = resolvedRules().attachToParent;
    if (!rule && parent != nullptr) {
      rule = parent->resolvedRules().attachToParent;
    }
    return rule.value_or(true);
  }

  void View::reconcileAttachment() {
    View* parent = m_mapped && wantsAttach() ? shellParent() : nullptr;
    if (parent == m_attachedTo) {
      return;
    }
    if (parent != nullptr) {
      attach(parent);
    } else {
      detach();
    }
  }

  void View::reconcileDialogAttachments() {
    // Only a rule can make a parent's app id or title matter to its dialogs; without one, skip the registry scan.
    const auto decides = [](const WindowRule& rule) { return rule.attachToParent.has_value(); };
    if (std::ranges::none_of(config().windowRules, decides)) {
      return;
    }
    for (const auto& entry : m_server->registry().all()) {
      if (View* child = entry.get(); child != this && child->mapped() && child->shellParent() == this) {
        child->reconcileAttachment();
      }
    }
  }

  void View::attach(View* parent) {
    resetResizePhysics();
    const View* focused = fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface);
    const bool takesInput = !xwayland()
        && focused != nullptr
        && (focused->placementRoot() == parent->placementRoot() || focused->placementRoot() == placementRoot());
    if (m_attachedTo != nullptr) {
      unlinkAttachment();
    } else {
      if (m_windowedFullscreen) {
        setWindowedFullscreen(false);
      }
      if (scheduledFullscreen() || currentFullscreen()) {
        setFullscreen(false);
      }
      if (xwayland()) {
        // A previously independent tool returns to its fixed client size, even mid-resize.
        cancelSizeAnimation();
        clearFloatingSizeRequest();
        m_xScheduled = {};
      }
      m_pinned = false;
      m_restoreTiledAfterUnpin = false;
      m_restorePinnedAfterFullscreen = false;
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        scratchpad->remove(this);
      }
      if (m_workspace != nullptr) {
        setWorkspace(nullptr, false);
      }
      m_displacedHome.reset();
      if (m_tiled) {
        m_tiled = false;
        m_tiledSizeRequest.reset();
        setTiledState(
            config().appearance.preferNoCsd ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0
        );
      }
      if (xwayland()) {
        dropMaximizedForResize();
      }
      if (scheduledMaximized()) {
        setMaximizedState(false);
      }
      m_floatingMaximized = false;
      m_remaximizeOnTile = false;
      m_maximizedToEdges = false;
      m_restoreMaximizedToEdges = false;
      m_alone.openingSeed = AloneSeed::None;
      cancelPositionAnimation();
    }

    m_attachedTo = parent;
    parent->m_attachments.push_back(this);
    // The attach re-parent supersedes any deferred re-home, and setSceneParent
    // also runs the leaving-drag-tree bookkeeping (riders follow, then the tree
    // demotes) that a raw reparent would skip. It syncs the shadow pool itself.
    m_pendingHomeParent = nullptr;
    m_releaseRehomeArmed = false;
    setSceneParent(parent->m_attachmentTree);
    setOnActiveWorkspace(true);
    setNodeEnabled(true);
    parent->layoutAttachments();
    parent->retargetModalShade();
    notifyOutputScale();
    enterForeignOutput();
    refreshStateRuleEffects();
    m_server->scheduleIpcWindowsEvent();
    syncMinimizeEligibility();
    // The application waits on a modal dialog, so the window it attaches to shows.
    if (View* root = placementRoot(); !attachedUtility() && root->minimized()) {
      root->setMinimized(false);
    }
    if (DesktopOutput* output = currentOutput()) {
      output->presentationChanged();
    }
    if (Overview* overview = m_server->overview()) {
      overview->onViewAttachmentsChanged(parent);
    }
    if (takesInput) {
      m_server->focus().focusView(placementRoot(), FocusReason::Directional);
    } else if (attachedUtility() && focused == this) {
      // Keep the keyboard only if the tool is still visible in its new home.
      m_server->focus().refocus();
    }
  }

  View* View::unlinkAttachment(UnlinkCoords coords) {
    View* parent = m_attachedTo;
    double x = 0.0;
    double y = 0.0;
    static_cast<void>(sceneNodePresentationCoords(&m_sceneTree->node, &x, &y));
    if (coords == UnlinkCoords::WorkspaceLocal) {
      if (const View* root = placementRoot(); root->m_workspace != nullptr && !root->pinned()) {
        x -= root->m_workspace->slideX();
        y -= root->m_workspace->slideY();
      }
    }
    std::erase(parent->m_attachments, this);
    m_attachedTo = nullptr;
    wlr_scene_node_reparent(&m_sceneTree->node, m_server->sceneRoots().tree(SceneRoot::Windows));
    setLayoutTarget(static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)));
    setScenePosition(x, y);
    parent->layoutAttachments();
    parent->retargetModalShade();
    if (Overview* overview = m_server->overview()) {
      overview->onViewAttachmentsChanged(parent);
    }
    return parent;
  }

  void View::detach() {
    if (m_attachedTo == nullptr) {
      return;
    }
    const bool heldInput = fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface) == this;
    View* root = placementRoot();
    unlinkAttachment();
    ScratchpadManager* scratchpad = m_server->scratchpadManager();
    // A scratchpad's window brings its dialog in through the manager, which records the membership first.
    if (root->m_workspace != nullptr && (scratchpad == nullptr || !scratchpad->contains(root))) {
      setWorkspace(root->m_workspace, false);
    } else if (
        scratchpad == nullptr
        || !scratchpad->assignFromParent(
            this, root,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = root->currentOutput(),
                .focusOrigin = scratchpad->outputFor(root),
                .restoreTiled = false,
                .updateRestoreLocation = true,
            }
        )
    ) {
      setOnActiveWorkspace(true);
    }
    if (xwayland()) {
      clampFloatingPosition();
    }
    rememberFloatingPosition();
    syncOwnedPresentation();
    raiseToTop();
    if (heldInput) {
      m_server->focus().focusView(this, FocusReason::Directional);
    }
    syncMinimizeEligibility();
  }

  void View::releaseAttachments() {
    // Attaching or detaching edits the list, so walk a copy.
    const std::vector<View*> attachments = m_attachments;
    for (View* attachment : attachments) {
      if (m_attachedTo != nullptr && !attachment->attachedUtility()) {
        attachment->attach(m_attachedTo);
      } else {
        attachment->detach();
      }
    }
  }

  void View::layoutAttachments() {
    if (m_attachments.empty()) {
      return;
    }
    // Clamp against the resting position so attachments move with the frame throughout a scroll.
    wlr_box area{};
    if (const DesktopOutput* output = currentOutput(); output != nullptr) {
      area = scheduledFullscreen() ? fullscreenArea() : output->usableArea();
      if (xwayland()) {
        // A side tool can still intersect the output after its owning column has scrolled completely away.
        const wlr_box box = output->layoutBox();
        wlr_box overlap{};
        const wlr_fbox fpresented = fractionalPresentedBox();
        const int left = static_cast<int>(std::floor(fpresented.x));
        const int top = static_cast<int>(std::floor(fpresented.y));
        const wlr_box presented{
            .x = left,
            .y = top,
            .width = static_cast<int>(std::ceil(fpresented.x + fpresented.width)) - left,
            .height = static_cast<int>(std::ceil(fpresented.y + fpresented.height)) - top,
        };
        wlr_scene_node_set_enabled(
            &m_attachmentTree->node,
            dragPresentationOwnsVisibility() || wlr_box_intersection(&overlap, &presented, &box)
        );
      }
    }
    const int restX = layoutTargetX();
    const int restY = layoutTargetY();
    for (View* attachment : m_attachments) {
      const bool utility = attachment->attachedUtility();
      if (utility) {
        attachment->applyXwaylandScale(m_xScale);
      }
      const auto [width, height] = attachment->floatingSize();
      const wlr_box sized{.x = 0, .y = 0, .width = width, .height = height};
      const int inset = attachment->borderInset();
      FloatingPoint offset;
      if (utility) {
        const XwaylandFrameExtents owner = xwaylandFrameExtents();
        const XwaylandFrameExtents tool = attachment->xwaylandFrameExtents();
        offset = {
            attachment->m_xUtilityOffset.x + xToLayoutLength(tool.left - owner.left),
            attachment->m_xUtilityOffset.y + xToLayoutLength(tool.top - owner.top),
        };
      }
      const int x = attachmentOffset(
          restX, m_presentedBox.width, utility ? width : attachment->presentedWidth(sized), area.x, area.width, inset,
          utility ? std::optional(offset.x) : std::nullopt
      );
      const int y = attachmentOffset(
          restY, m_presentedBox.height, utility ? height : attachment->presentedHeight(sized), area.y, area.height,
          inset, utility ? std::optional(offset.y) : std::nullopt
      );
      wlr_scene_node_set_position(&attachment->m_sceneTree->node, x, y);
      if (utility) {
        attachment->syncXwaylandConfigure();
      }
      attachment->applyPresentation({
          .x = m_presentedBox.x + x,
          .y = m_presentedBox.y + y,
          .width = width,
          .height = height,
      });
    }
  }

  void View::retargetModalShade() {
    // The fade is already headed where it belongs, whether it is still running or has landed.
    if ((m_modalShadeAlpha.target() > 0.5) == blocked()) {
      return;
    }
    const double target = blocked() ? 1.0 : 0.0;
    const auto& animation = config().animation;
    if (animation.enabled && animation.dialogs.enabled && m_mapped) {
      m_modalShadeAlpha.retarget(target, animation.dialogs.durationMs, animation.dialogs.curve);
      scheduleFrame();
    } else {
      m_modalShadeAlpha.snap(target);
    }
    syncModalShade();
  }

  void View::syncModalShade() {
    const auto alpha =
        static_cast<float>(std::clamp(m_modalShadeAlpha.current() * config().animation.dialogs.dim, 0.0, 1.0));
    if (m_modalShade == nullptr) {
      if (alpha <= 0.0F) {
        return;
      }
      static constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
      m_modalShade = wlr_scene_rect_create(m_sceneTree, 0, 0, kClear.data());
      // Presses go through to the window underneath, which hands them to its dialog.
      m_modalShade->accepts_input = false;
      wlr_scene_node_place_below(&m_modalShade->node, &m_attachmentTree->node);
    }
    const std::array<float, 4> color{0.0F, 0.0F, 0.0F, alpha};
    wlr_scene_rect_set_color(m_modalShade, color.data());
    wlr_scene_rect_set_size(m_modalShade, m_presentedBox.width, m_presentedBox.height);
    wlr_scene_rect_set_corner_radius(m_modalShade, surfaceRadius());
    wlr_scene_node_set_enabled(&m_modalShade->node, alpha > 0.0F);
  }

} // namespace umbriel
