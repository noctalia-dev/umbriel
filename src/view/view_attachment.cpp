#include "view/view_attachment.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/presentation_coords.h"
#include "scene/scene_roots.h"
#include "view/foreign_toplevel.h"
#include "view/registry.h"
#include "view/view.h"
#include "view/view_services.h"
#include "view/xwayland_role.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <vector>

namespace umbriel {

  ViewAttachment::ViewAttachment(View& view, const ViewServices& services)
      : m_view(view), m_roots(services.scene.roots), m_events(services.session.events), m_seat(services.session.seat),
        m_views(services.desktop.views), m_scratchpads(services.desktop.scratchpads),
        m_overview(services.desktop.overview), m_focus(services.focus) {}

  View* ViewAttachment::root() {
    View* root = &m_view;
    while (root->attachment().parent() != nullptr) {
      root = root->attachment().parent();
    }
    return root;
  }

  const View* ViewAttachment::root() const {
    const View* root = &m_view;
    while (root->attachment().parent() != nullptr) {
      root = root->attachment().parent();
    }
    return root;
  }

  View* ViewAttachment::inputDelegate() {
    View* delegate = utility() ? &m_view : root();
    while (delegate->attachment().blocked()) {
      delegate = delegate->attachment().children().back();
    }
    return delegate;
  }

  View* ViewAttachment::shellParent() const {
    constexpr int kMaxTransientDepth = 16;
    const auto directParent = [](const View* view) -> View* {
      wlr_surface* parentSurface = view->role().parentSurface();
      if (parentSurface == nullptr) {
        return nullptr;
      }
      View* parent = View::fromSurface(parentSurface);
      if (parent == view || parent == nullptr || !parent->mapped()) {
        return nullptr;
      }
      return parent;
    };

    View* parent = directParent(&m_view);
    if (parent == nullptr) {
      return nullptr;
    }
    const View* ancestor = parent;
    for (int depth = 0; depth < kMaxTransientDepth; ++depth) {
      ancestor = directParent(ancestor);
      if (ancestor == nullptr) {
        return parent;
      }
      if (ancestor == &m_view) {
        return nullptr;
      }
    }
    return nullptr;
  }

  View* ViewAttachment::transientParent() const {
    if (!m_view.mapped()) {
      return nullptr;
    }
    if (m_parent != nullptr) {
      return m_parent;
    }
    View* parent = shellParent();
    if (parent == nullptr) {
      return nullptr;
    }
    if (m_view.ownWorkspace() != nullptr && parent->ownWorkspace() == m_view.ownWorkspace()) {
      return parent;
    }
    if (!m_scratchpads.contains(&m_view) || !m_scratchpads.contains(parent)) {
      return nullptr;
    }
    const std::string_view name = m_scratchpads.nameFor(&m_view);
    return !name.empty() && m_scratchpads.nameFor(parent) == name ? parent : nullptr;
  }

  void ViewAttachment::onDialogSetModal(wl_listener* listener, void* /*data*/) {
    ViewAttachment* self = wl_container_of(listener, self, m_dialogSetModal); // NOLINT(modernize-use-auto)
    self->reconcile();
  }

  void ViewAttachment::onDialogDestroy(wl_listener* listener, void* /*data*/) {
    ViewAttachment* self = wl_container_of(listener, self, m_dialogDestroy); // NOLINT(modernize-use-auto)
    self->releaseDialog();
    self->reconcile();
  }

  void ViewAttachment::setDialog(wlr_xdg_dialog_v1* dialog) {
    releaseDialog();
    m_dialog = dialog;
    m_dialogSetModal.notify = onDialogSetModal;
    wl_signal_add(&dialog->events.set_modal, &m_dialogSetModal);
    m_dialogDestroy.notify = onDialogDestroy;
    wl_signal_add(&dialog->events.destroy, &m_dialogDestroy);
    reconcile();
  }

  void ViewAttachment::releaseDialog() {
    if (m_dialog == nullptr) {
      return;
    }
    wl_list_remove(&m_dialogSetModal.link);
    wl_list_remove(&m_dialogDestroy.link);
    m_dialog = nullptr;
  }

  bool ViewAttachment::wantsAttach() {
    View* parent = shellParent();
    if (m_view.role().xwayland()) {
      // A tool can map before its owner. Keep its client geometry until the owner maps.
      if (!m_view.role().positionedUtility()) {
        return false;
      }
    } else {
      if (!config().general.attachModalDialogs || parent == nullptr || parent->role().toplevel() == nullptr) {
        return false;
      }
      const bool modal = m_dialog != nullptr && m_dialog->modal;
      // A cross-client xdg-foreign parent is how a portal parents its dialogs.
      if (!modal
          && wl_resource_get_client(m_view.role().toplevel()->resource)
              == wl_resource_get_client(parent->role().toplevel()->resource)) {
        return false;
      }
    }
    for (const View* ancestor = parent; ancestor != nullptr; ancestor = ancestor->attachment().parent()) {
      if (ancestor == &m_view) {
        return false;
      }
    }
    // The child's rule wins over a rule written for the application that owns it.
    std::optional<bool> rule = m_view.rules().resolved().attachToParent;
    if (!rule && parent != nullptr) {
      rule = parent->rules().resolved().attachToParent;
    }
    return rule.value_or(true);
  }

  void ViewAttachment::reconcile() {
    View* parent = m_view.mapped() && wantsAttach() ? shellParent() : nullptr;
    if (parent == m_parent) {
      return;
    }
    if (parent != nullptr) {
      attach(parent);
    } else {
      detach();
    }
  }

  void ViewAttachment::reconcileDialogs() {
    // Only a rule can make a parent's app id or title matter to its dialogs; without one, skip the registry scan.
    const auto decides = [](const WindowRule& rule) { return rule.attachToParent.has_value(); };
    if (std::ranges::none_of(config().windowRules, decides)) {
      return;
    }
    for (const auto& entry : m_views.all()) {
      if (View* child = entry.get();
          child != &m_view && child->mapped() && child->attachment().shellParent() == &m_view) {
        child->attachment().reconcile();
      }
    }
  }

  void ViewAttachment::attach(View* parent) {
    m_view.drag().resetResizePhysics();
    const View* focused = View::fromSurface(m_seat.surface());
    const bool takesInput = !m_view.role().xwayland()
        && focused != nullptr
        && (focused->attachment().root() == parent->attachment().root() || focused->attachment().root() == root());
    if (m_parent != nullptr) {
      unlink();
    } else {
      if (m_view.role().windowedFullscreen()) {
        m_view.fullscreen().setWindowed(false);
      }
      if (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()) {
        m_view.fullscreen().set(false);
      }
      if (m_view.role().xwayland()) {
        // A previously independent tool returns to its fixed client size, even mid-resize.
        m_view.presentation().cancelSizeAnimation();
        m_view.floatingSize().clearRequest();
        m_view.role().xwayland()->releaseSize();
      }
      m_view.placement().dropPinned();
      m_view.fullscreen().forgetPinned();
      m_scratchpads.remove(&m_view);
      if (m_view.ownWorkspace() != nullptr) {
        m_view.setWorkspace(nullptr, false);
      }
      m_view.clearDisplaced();
      if (m_view.placement().tiled()) {
        m_view.placement().setOpening(false);
        m_view.presentation().forgetTiledRequest();
        m_view.role().setTiled(
            config().appearance.preferNoCsd ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0
        );
      }
      if (m_view.role().xwayland()) {
        m_view.maximize().dropForResize();
      }
      if (m_view.role().scheduledMaximized()) {
        m_view.maximize().setState(false);
      }
      m_view.maximize().reset();
      m_view.alone().seedOpening(AloneEffects::Seed::None);
      m_view.motion().cancel();
    }

    m_parent = parent;
    parent->attachment().m_children.push_back(&m_view);
    // The attach re-parent supersedes any deferred re-home, and setSceneParent
    // also runs the leaving-drag-tree bookkeeping (riders follow, then the tree
    // demotes) that a raw reparent would skip. It syncs the shadow pool itself.
    m_view.drag().cancelRehome();
    m_view.stacking().setParent(parent->attachment().tree());
    m_view.setOnActiveWorkspace(true);
    m_view.setNodeEnabled(true);
    parent->attachment().layoutChildren();
    parent->attachment().retargetModalShade();
    m_view.notifyOutputScale();
    m_view.foreign().enterOutput();
    m_view.ruleEffects().refreshState();
    m_events.changed(StateEvent::Windows);
    m_view.minimize().syncEligibility();
    // The application waits on a modal dialog, so the window it attaches to shows.
    if (View* top = root(); !utility() && top->minimize().minimized()) {
      top->minimize().set(false);
    }
    if (DesktopOutput* output = m_view.currentOutput()) {
      output->presentationChanged();
    }
    m_overview.onViewAttachmentsChanged(parent);
    if (takesInput) {
      m_focus.focusView(root(), FocusReason::Directional);
    } else if (utility() && focused == &m_view) {
      // Keep the keyboard only if the tool is still visible in its new home.
      m_focus.refocus();
    }
  }

  View* ViewAttachment::unlink(Coords coords) {
    View* parent = m_parent;
    double x = 0.0;
    double y = 0.0;
    static_cast<void>(sceneNodePresentationCoords(&m_view.sceneTree()->node, &x, &y));
    if (coords == Coords::WorkspaceLocal) {
      if (const View* top = root(); top->workspace() != nullptr && !top->placement().pinned()) {
        x -= top->workspace()->transition().x();
        y -= top->workspace()->transition().y();
      }
    }
    std::erase(parent->attachment().m_children, &m_view);
    m_parent = nullptr;
    wlr_scene_node_reparent(&m_view.sceneTree()->node, m_roots.tree(SceneRoot::Windows));
    m_view.motion().setLayoutTarget(static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)));
    m_view.motion().setScenePosition(x, y);
    parent->attachment().layoutChildren();
    parent->attachment().retargetModalShade();
    m_overview.onViewAttachmentsChanged(parent);
    return parent;
  }

  void ViewAttachment::detach() {
    if (m_parent == nullptr) {
      return;
    }
    const bool heldInput = View::fromSurface(m_seat.surface()) == &m_view;
    View* top = root();
    unlink();
    ScratchpadManager& scratchpad = m_scratchpads;
    // A scratchpad's window brings its dialog in through the manager, which records the membership first.
    if (top->workspace() != nullptr && !scratchpad.contains(top)) {
      m_view.setWorkspace(top->workspace(), false);
    } else if (!scratchpad.assignFromParent(
                   &m_view, top,
                   ScratchpadManager::AutomaticAdmission{
                       .restoreOutput = top->currentOutput(),
                       .focusOrigin = scratchpad.outputFor(top),
                       .restoreTiled = false,
                       .updateRestoreLocation = true,
                   }
               )) {
      m_view.setOnActiveWorkspace(true);
    }
    if (m_view.role().xwayland()) {
      m_view.floatingGeometry().clampPosition();
    }
    m_view.floatingGeometry().rememberPosition();
    m_view.presentation().sync();
    m_view.stacking().raise();
    if (heldInput) {
      m_focus.focusView(&m_view, FocusReason::Directional);
    }
    m_view.minimize().syncEligibility();
  }

  void ViewAttachment::releaseChildren() {
    // Attaching or detaching edits the list, so walk a copy.
    const std::vector<View*> attachments = m_children;
    for (View* attachment : attachments) {
      if (m_parent != nullptr && !attachment->attachment().utility()) {
        attachment->attachment().attach(m_parent);
      } else {
        attachment->attachment().detach();
      }
    }
  }

  void ViewAttachment::createTree() { m_tree = wlr_scene_tree_create(m_view.sceneTree()); }

  void ViewAttachment::release() {
    releaseDialog();
    // Teardown follows the registry's order, so either end of an attachment can go first.
    if (attached()) {
      unlink();
    }
    for (View* attachment : m_children) {
      attachment->attachment().m_parent = nullptr;
      wlr_scene_node_reparent(&attachment->sceneTree()->node, m_roots.tree(SceneRoot::Windows));
    }
    m_children.clear();
  }

  bool ViewAttachment::utility() const { return attached() && m_view.role().xwayland() != nullptr; }

  bool ViewAttachment::blocked() const { return m_view.role().xwayland() == nullptr && !m_children.empty(); }

  bool ViewAttachment::tickShade(double nowMsec) {
    if (!m_modalShadeAlpha.tick(nowMsec)) {
      return false;
    }
    m_modalShadeAlpha.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
    syncModalShade();
    return m_modalShadeAlpha.animating();
  }

  void ViewAttachment::layoutChildren() {
    if (m_children.empty()) {
      return;
    }
    // Clamp against the resting position so attachments move with the frame throughout a scroll.
    wlr_box area{};
    if (const DesktopOutput* output = m_view.currentOutput(); output != nullptr) {
      area = m_view.role().scheduledFullscreen() ? m_view.fullscreen().area() : output->usableArea();
      if (m_view.role().xwayland()) {
        // A side tool can still intersect the output after its owning column has scrolled completely away.
        const wlr_box box = output->layoutBox();
        wlr_box overlap{};
        const wlr_fbox fpresented = m_view.motion().presentedBox();
        const int left = static_cast<int>(std::floor(fpresented.x));
        const int top = static_cast<int>(std::floor(fpresented.y));
        const wlr_box presented{
            .x = left,
            .y = top,
            .width = static_cast<int>(std::ceil(fpresented.x + fpresented.width)) - left,
            .height = static_cast<int>(std::ceil(fpresented.y + fpresented.height)) - top,
        };
        wlr_scene_node_set_enabled(
            &m_tree->node, m_view.dragPresentationOwnsVisibility() || wlr_box_intersection(&overlap, &presented, &box)
        );
      }
    }
    const int restX = m_view.motion().targetX();
    const int restY = m_view.motion().targetY();
    for (View* attachment : m_children) {
      const bool utility = attachment->attachment().utility();
      if (utility) {
        attachment->role().xwayland()->applyScale(m_view.role().xwayland()->scale());
      }
      const auto [width, height] = attachment->floatingSize().current();
      const wlr_box sized{.x = 0, .y = 0, .width = width, .height = height};
      const int inset = attachment->chrome().borderInset();
      FloatingPoint offset;
      if (utility) {
        const XwaylandRole& ownerRole = *m_view.role().xwayland();
        const XwaylandRole& toolRole = *attachment->role().xwayland();
        const XwaylandFrameExtents owner = ownerRole.frameExtents();
        const XwaylandFrameExtents tool = toolRole.frameExtents();
        offset = {
            toolRole.utilityOffset().x + ownerRole.toLayout(tool.left - owner.left),
            toolRole.utilityOffset().y + ownerRole.toLayout(tool.top - owner.top),
        };
      }
      const WindowPresentation& shown = attachment->presentation();
      const wlr_box& parentBox = m_view.presentation().box();
      const int x = attachmentOffset(
          {restX, parentBox.width}, utility ? width : shown.presentedWidth(sized), {area.x, area.width}, inset,
          utility ? std::optional(offset.x) : std::nullopt
      );
      const int y = attachmentOffset(
          {restY, parentBox.height}, utility ? height : shown.presentedHeight(sized), {area.y, area.height}, inset,
          utility ? std::optional(offset.y) : std::nullopt
      );
      wlr_scene_node_set_position(&attachment->sceneTree()->node, x, y);
      if (utility) {
        attachment->role().placementChanged();
      }
      attachment->presentation().apply({
          .x = m_view.presentation().box().x + x,
          .y = m_view.presentation().box().y + y,
          .width = width,
          .height = height,
      });
    }
  }

  void ViewAttachment::retargetModalShade() {
    // The fade is already headed where it belongs, whether it is still running or has landed.
    if ((m_modalShadeAlpha.target() > 0.5) == blocked()) {
      return;
    }
    const double target = blocked() ? 1.0 : 0.0;
    const auto& animation = config().animation;
    if (animation.enabled && animation.dialogs.enabled && m_view.mapped()) {
      m_modalShadeAlpha.retarget(target, animation.dialogs.durationMs, animation.dialogs.curve);
      m_view.scheduleFrame();
    } else {
      m_modalShadeAlpha.snap(target);
    }
    syncModalShade();
  }

  void ViewAttachment::syncModalShade() {
    const auto alpha =
        static_cast<float>(std::clamp(m_modalShadeAlpha.current() * config().animation.dialogs.dim, 0.0, 1.0));
    if (m_modalShade == nullptr) {
      if (alpha <= 0.0F) {
        return;
      }
      static constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
      m_modalShade = wlr_scene_rect_create(m_view.sceneTree(), 0, 0, kClear.data());
      // Presses go through to the window underneath, which hands them to its dialog.
      m_modalShade->accepts_input = false;
      wlr_scene_node_place_below(&m_modalShade->node, &m_tree->node);
    }
    const std::array<float, 4> color{0.0F, 0.0F, 0.0F, alpha};
    wlr_scene_rect_set_color(m_modalShade, color.data());
    wlr_scene_rect_set_size(m_modalShade, m_view.presentation().box().width, m_view.presentation().box().height);
    wlr_scene_rect_set_corner_radius(m_modalShade, m_view.chrome().surfaceRadius());
    wlr_scene_node_set_enabled(&m_modalShade->node, alpha > 0.0F);
  }

} // namespace umbriel
