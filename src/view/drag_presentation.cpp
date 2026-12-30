#include "view/drag_presentation.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/animation_transition.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/presentation_coords.h"
#include "scene/scene_roots.h"
#include "scene/ssd_frame.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace umbriel {

  namespace {
    DragPhysics::ResizeAxes toResizeAxes(uint32_t edges) {
      const int8_t x = (edges & WLR_EDGE_LEFT) != 0 ? -1 : ((edges & WLR_EDGE_RIGHT) != 0 ? 1 : 0);
      const int8_t y = (edges & WLR_EDGE_TOP) != 0 ? -1 : ((edges & WLR_EDGE_BOTTOM) != 0 ? 1 : 0);
      return {.x = x, .y = y};
    }
  } // namespace

  DragPresentation::DragPresentation(View& view, const ViewServices& services)
      : m_view(view), m_roots(services.scene.roots), m_clock(services.scene.clock),
        m_effectRegistry(services.scene.effects), m_hold(services.hold) {}

  bool DragPresentation::presented() const {
    if (m_hold.moves(&m_view)) {
      return true;
    }
    // A released sheet is presented here only while its spring is displaced: a
    // settled node that has not been re-homed yet is resting, not presented.
    return m_view.sceneTree()->node.parent == m_roots.tree(SceneRoot::Drag) && displaced();
  }

  bool DragPresentation::displaced() const { return m_physics.active() || m_physics.grabbed(); }

  void DragPresentation::releaseResize() {
    if (m_resizeAxes.active()) {
      m_physics.release();
      m_resizeAxes = {};
    }
  }

  void DragPresentation::deferRehome(wlr_scene_tree* parent) { m_pendingHomeParent = parent; }

  void DragPresentation::cancelRehome() {
    m_pendingHomeParent = nullptr;
    m_releaseRehomeArmed = false;
  }

  bool DragPresentation::tick(double nowMsec) {
    if (!displaced()) {
      return false;
    }
    if (!enabled()) {
      // Without the program (physics turned off), the window stays rigid for the rest of the drag.
      reset();
      return false;
    }
    if (m_resizeAxes.active()) {
      stepResizePhysics();
    } else {
      fit(false);
    }
    if (!m_physics.active()) {
      return false;
    }
    // The vblank a frame ticks from can precede the instant the sheet woke, so a step never runs backwards.
    const double elapsed = std::max(0.0, nowMsec - m_physicsMsec);
    m_physicsMsec = std::max(m_physicsMsec, nowMsec);
    // The stall guard compares against the output's refresh period; 0 when the output reports none.
    const DesktopOutput* output = m_view.currentOutput();
    const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
    const double cadenceS = refreshMhz > 0 ? 1000.0 / refreshMhz : 0.0;
    const bool active = m_physics.tick(elapsed / 1000.0, cadenceS);
    if (!active && !m_physics.grabbed()) {
      m_mode = Mode::None;
    }
    return active;
  }

  void DragPresentation::bindSlot() {
    fx_animation_parameters parameters{};
    parameters.progress = 1.0F;
    parameters.linear_progress = 1.0F;
    parameters.direction = 1.0F;
    parameters.transition_id = m_physics.transitionId();
    parameters.expand = expand();
    if (fx_uniform* sheet =
            fx_parameters_add_uniform(&parameters, "umbriel_deformation", FX_UNIFORM_VEC2, DragPhysics::kPoints)) {
      const DragPhysics::Sheet coefficients = m_physics.normalizedPolynomial();
      for (int i = 0; i < DragPhysics::kPoints; ++i) {
        sheet->floats[i * 2] = coefficients[i][0];
        sheet->floats[i * 2 + 1] = coefficients[i][1];
      }
    }
    wlr_scene_node_set_animation(
        &m_view.contentTree()->node, FX_SLOT_DRAG, m_effectRegistry.deformationShader(), &parameters
    );
    m_slotBound = true;
  }

  void DragPresentation::slotCleared() { m_slotBound = false; }

  void DragPresentation::syncSlot() {
    if (displaced() && !enabled()) {
      reset();
    }
    if (m_physics.active()) {
      bindSlot();
    } else if (m_slotBound) {
      wlr_scene_node_set_animation(&m_view.contentTree()->node, FX_SLOT_DRAG, nullptr, nullptr);
      m_slotBound = false;
    }
  }

  void DragPresentation::closeReleaseWindow() { m_releaseRehomeArmed = false; }

  void DragPresentation::flushRehome() {
    if (m_pendingHomeParent == nullptr) {
      return;
    }
    wlr_scene_tree* target = m_pendingHomeParent;
    m_pendingHomeParent = nullptr;
    m_releaseRehomeArmed = false;
    m_view.stacking().setParent(target);
  }

  void DragPresentation::enter(bool preservePendingSize) {
    if (!preservePendingSize) {
      m_view.floatingSize().clearRequest();
    }
    m_view.motion().cancel();
    m_opacity = config().appearance.dragOpacity;
    setHintVisible(false);
    m_view.opacity().reapply();
    if (m_view.inScratchpad()) {
      // A scratchpad lifted over fullscreen sits above the drag tree's usual place; keep the member above its backdrop.
      m_roots.liftDragAbove(SceneRoot::Scratchpads);
    } else if (m_view.placement().ownPinned()) {
      m_roots.liftDragAbove(SceneRoot::Pinned);
    } else if (m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->floatingLayerRaised()) {
      m_roots.liftDragAbove(SceneRoot::Fullscreen);
    }
    m_view.stacking().setParent(m_roots.tree(SceneRoot::Drag));
    m_view.setNodeEnabled(true);
    m_view.presentation().resetClip();
    m_view.stacking().raise();
  }

  void DragPresentation::setHintVisible(bool visible) {
    // A translucent drag or a hint below the window needs the live scene, outside the cached background blur.
    const bool live = visible || m_opacity < 1.0F;
    if (m_blurLive == live) {
      return;
    }
    m_blurLive = live;
    m_view.chrome().decoration().setBlurLive(live);
    if (m_view.chrome().ssdFrame() != nullptr) {
      m_view.chrome().ssdFrame()->setBlurLive(live);
    }
  }

  DragPhysics::Tuning DragPresentation::tuning() const {
    const auto& drag = config().animation.windowsDrag;
    return DragPhysics::Tuning{
        .stiffness = static_cast<float>(drag.stiffness),
        .damping = static_cast<float>(drag.damping),
        .coupling = static_cast<float>(drag.coupling),
        .pointerResponse = static_cast<float>(drag.pointerResponse),
        .maxDisplacementPx = static_cast<float>(drag.maxDisplacementPx),
        .settleAfterPauseS = drag.settleAfterPauseS,
    };
  }

  bool DragPresentation::beginPhysics(double localX, double localY) {
    // Null while animations or physics are off, or when the program failed to compile: the window stays rigid.
    if (m_effectRegistry.deformationShader() == nullptr || !config().animation.windowsDrag.physics) {
      return false;
    }
    m_resizeAxes = {};
    m_grabX = localX;
    m_grabY = localY;
    const std::optional<Fit> fit = currentFit();
    if (!fit) {
      return false;
    }
    m_bounds = fit->bounds;
    m_mode = Mode::Drag;
    m_physics.begin(
        static_cast<float>(fit->bounds.width), static_cast<float>(fit->bounds.height), fit->grab[0], fit->grab[1],
        m_physics.active() ? m_physics.transitionId() : nextAnimationTransitionId(), tuning()
    );
    return true;
  }

  void DragPresentation::beginResizePhysics(uint32_t edges) {
    if (m_effectRegistry.deformationShader() == nullptr || !config().animation.windowsResize.physics) {
      return;
    }
    const DragPhysics::ResizeAxes axes = toResizeAxes(edges);
    if (!axes.active()) {
      return;
    }
    const std::optional<wlr_box> bounds = drawnBounds();
    if (!bounds) {
      return;
    }
    m_bounds = *bounds;
    m_resizeAxes = axes;
    m_mode = Mode::Resize;
    const std::array<float, 2> pin = DragPhysics::resizePin(axes);
    m_physics.begin(
        static_cast<float>(bounds->width), static_cast<float>(bounds->height), pin[0], pin[1],
        m_physics.active() ? m_physics.transitionId() : nextAnimationTransitionId(), tuning()
    );
  }

  void DragPresentation::setGrab(double localX, double localY) {
    m_grabX = localX;
    m_grabY = localY;
    fit(true);
  }

  void DragPresentation::fit(bool grabMoved) {
    if (!m_physics.grabbed() && !m_physics.active()) {
      return;
    }
    const std::optional<Fit> next = currentFit();
    if (!next || (!grabMoved && wlr_box_equal(&next->bounds, &m_bounds))) {
      return;
    }
    // The sheet spans the box the drag slot draws over, which follows presented resizes and decorations.
    m_bounds = next->bounds;
    m_physics.resize(
        static_cast<float>(next->bounds.width), static_cast<float>(next->bounds.height), next->grab[0], next->grab[1]
    );
  }

  void DragPresentation::stepResizePhysics() {
    if (!m_physics.grabbed() || !m_resizeAxes.active()) {
      return;
    }
    const std::optional<wlr_box> bounds = drawnBounds();
    if (!bounds || wlr_box_equal(&*bounds, &m_bounds)) {
      return;
    }
    const auto dw = static_cast<float>(bounds->width - m_bounds.width);
    const auto dh = static_cast<float>(bounds->height - m_bounds.height);
    m_bounds = *bounds;
    const std::array<float, 2> pin = DragPhysics::resizePin(m_resizeAxes);
    m_physics.resize(static_cast<float>(bounds->width), static_cast<float>(bounds->height), pin[0], pin[1]);
    const bool wasActive = m_physics.active();
    m_physics.moveResize(dw, dh, m_resizeAxes);
    wake(wasActive);
  }

  std::optional<wlr_box> DragPresentation::drawnBounds() const {
    wlr_box bounds{};
    if (!wlr_scene_node_effect_bounds(&m_view.contentTree()->node, &bounds)) {
      return std::nullopt;
    }
    return bounds;
  }

  std::optional<DragPresentation::Fit> DragPresentation::currentFit() const {
    const std::optional<wlr_box> bounds = drawnBounds();
    if (!bounds) {
      return std::nullopt;
    }
    // The bounds are content-tree-local; the grab is frame-local.
    const auto grab = DragPhysics::grabIn(
        static_cast<float>(bounds->x), static_cast<float>(bounds->y), static_cast<float>(bounds->width),
        static_cast<float>(bounds->height), m_grabX - m_view.contentTree()->node.x,
        m_grabY - m_view.contentTree()->node.y
    );
    return Fit{.bounds = *bounds, .grab = grab};
  }

  bool DragPresentation::drawsOn(const DesktopOutput* output) const {
    double x = 0.0;
    double y = 0.0;
    if (output == nullptr || !sceneNodePresentationCoords(&m_view.contentTree()->node, &x, &y)) {
      return false;
    }
    const int margin = expand();
    const wlr_box drawn{
        static_cast<int>(std::lround(x)) + m_bounds.x - margin, static_cast<int>(std::lround(y)) + m_bounds.y - margin,
        m_bounds.width + 2 * margin, m_bounds.height + 2 * margin
    };
    const wlr_box outputBox = output->layoutBox();
    wlr_box overlap{};
    return wlr_box_intersection(&overlap, &drawn, &outputBox);
  }

  int DragPresentation::expand() const { return static_cast<int>(std::ceil(m_physics.displacementBound())) + 2; }

  bool DragPresentation::enabled() const {
    if (m_effectRegistry.deformationShader() == nullptr) {
      return false;
    }
    switch (m_mode) {
    case Mode::Drag:
      return config().animation.windowsDrag.physics;
    case Mode::Resize:
      return config().animation.windowsResize.physics;
    case Mode::None:
      return false;
    }
    return false;
  }

  void DragPresentation::reset() {
    m_physics = DragPhysics{};
    m_resizeAxes = {};
    m_mode = Mode::None;
    if (m_slotBound) {
      wlr_scene_node_set_animation(&m_view.contentTree()->node, FX_SLOT_DRAG, nullptr, nullptr);
      m_slotBound = false;
    }
  }

  void DragPresentation::wake(bool wasActive) {
    if (!m_physics.active()) {
      return;
    }
    if (!wasActive) {
      // Integration starts at the motion that wakes the sheet.
      m_physicsMsec = static_cast<double>(m_clock.nowMsec());
    }
    m_view.scheduleFrame();
  }

  void DragPresentation::move(double dx, double dy) {
    if (!m_physics.grabbed()) {
      return;
    }
    const bool wasActive = m_physics.active();
    m_physics.move(static_cast<float>(dx), static_cast<float>(dy));
    wake(wasActive);
  }

  void DragPresentation::endPhysics() {
    m_physics.release();
    // The resting re-home's wait covers the reparents the release issues.
    m_releaseRehomeArmed = true;
  }

  void DragPresentation::endResizePhysics() {
    if (!m_resizeAxes.active()) {
      return;
    }
    if (!enabled()) {
      reset();
      return;
    }
    stepResizePhysics();
    if (!m_view.floatingSize().pointerSettling()) {
      releaseResize();
    }
  }

  void DragPresentation::restoreHome() {
    // The drag derived its own presented size and crop; drop them so the
    // resting presentation below is re-applied through a real reconfigure.
    m_view.presentation().resetCrop();
    m_opacity = 1.0F;
    setHintVisible(false);
    m_view.opacity().reapply();
    if (m_view.placement().ownPinned()) {
      m_view.placement().restorePinnedSceneParent();
      if (m_view.ownWorkspace() != nullptr) {
        m_view.ownWorkspace()->syncViewPresentation(&m_view);
      }
      return;
    }

    m_view.stacking().setParent(m_view.stacking().homeTree());
    if (m_view.ownWorkspace() == nullptr) {
      m_view.setNodeEnabled(m_view.mapped() && m_view.ownWorkspaceShown());
      return;
    }
    m_view.setNodeEnabled(m_view.mapped() && m_view.ownWorkspaceShown());
    m_view.ownWorkspace()->restackFloatingViews();
    if (m_view.mapped()) {
      m_view.ownWorkspace()->syncViewPresentation(&m_view);
    }
  }

  void DragPresentation::resetResizePhysics() {
    if (m_mode == Mode::Resize) {
      reset();
    }
  }

} // namespace umbriel
