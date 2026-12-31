#include "overview/stage.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/tracy.h"
#include "overview/card.h"
#include "overview/hooks.h"
#include "overview/output_presentation.h"
#include "overview/preview_nodes.h"
#include "overview/spread.h"
#include "overview/zoom.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "scene/update_batch.h"
#include "view/animation_rules.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  namespace {
    // How much of the focused border color mixes into the unfocused one for a landing target that is not the live one.
    constexpr float kLandingTargetBlend = 0.4F;

    std::array<float, 4> mixColor(const std::array<float, 4>& from, const std::array<float, 4>& to, float amount) {
      std::array<float, 4> out{};
      for (size_t index = 0; index < out.size(); ++index) {
        out[index] = std::lerp(from[index], to[index], amount);
      }
      return out;
    }
  } // namespace

  OverviewStage::OverviewStage(
      const PreviewContext& context, const ViewRegistry& views, const LayerSurfaces& layers,
      const WorkspaceInventory& workspaces, const OverviewZoom& zoom, const OverviewHooks& hooks
  )
      : m_context(context), m_views(views), m_layers(layers), m_workspaces(workspaces), m_zoom(zoom), m_hooks(hooks),
        m_badges(*this) {}

  OverviewStage::~OverviewStage() = default;

  // -: lifecycle

  bool OverviewStage::build(std::unique_ptr<Spread> spread, bool mirrorBottomLayer) {
    UMBRIEL_ZONE("OverviewStage::build");
    m_spread = std::move(spread);
    m_badges.invalidate();
    if (m_spread != nullptr && m_spread->cardTree() == nullptr) {
      return false;
    }
    for (DesktopOutput* output : m_context.scene.outputs.all()) {
      const WorkspaceGroup* group = m_workspaces.groupOn(output);
      if (group == nullptr || group->workspaceCount() == 0 || !output->wlr()->enabled) {
        continue;
      }
      auto presentation = std::make_unique<OutputPresentation>(
          m_context, m_layers, m_workspaces, *output, mirrorBottomLayer,
          [this](OutputPresentation& committed) { layout(committed); }
      );
      if (presentation->tree() == nullptr) {
        continue;
      }
      OutputPresentation& added = *m_outputs.emplace_back(std::move(presentation));
      if (m_spread != nullptr) {
        m_spread->addOutput(added);
      }
      // Created bottom to top in window stacking order; restacking then sorts by row and focus.
      for (size_t row = 0; row < group->workspaceCount(); ++row) {
        if (const Workspace* workspace = group->workspaceAt(row)) {
          for (View* view : drawOrder(workspace->allViews())) {
            if (view != nullptr) {
              createCard(added, *view, row);
            }
          }
        }
      }
      restack(added);
    }
    if (m_spread != nullptr) {
      m_spread->raiseCards();
    }
    return !m_outputs.empty();
  }

  void OverviewStage::remove(OutputPresentation& output) {
    while (!output.cards().empty()) {
      releaseCard(output.take(*output.cards().front()));
    }
    std::erase_if(m_outputs, [&output](const auto& candidate) { return candidate.get() == &output; });
  }

  void OverviewStage::clear() {
    for (const auto& output : m_outputs) {
      while (!output->cards().empty()) {
        releaseCard(output->take(*output->cards().front()));
      }
    }
    // The strips hang under the outputs' trees and show their wallpaper copies.
    m_spread.reset();
    for (const auto& output : m_outputs) {
      output->output().markBlurBackgroundDirty();
      output->scheduleFrame();
    }
    m_outputs.clear();
    m_badges.reset();
    m_hoveredClose = nullptr;
    m_pressedClose = nullptr;
  }

  // -: lookup

  wlr_scene_tree* OverviewStage::tree() const { return m_context.scene.roots.tree(SceneRoot::Overview); }

  OutputPresentation* OverviewStage::on(const DesktopOutput* output) const {
    const auto it =
        std::ranges::find_if(m_outputs, [output](const auto& candidate) { return &candidate->output() == output; });
    return it != m_outputs.end() ? it->get() : nullptr;
  }

  OutputPresentation* OverviewStage::on(const Workspace* workspace) const {
    return workspace != nullptr && workspace->group() != nullptr ? on(workspace->group()->output()) : nullptr;
  }

  bool OverviewStage::holdsRow(const Workspace* workspace) const {
    return workspace != nullptr && std::ranges::any_of(m_outputs, [workspace](const auto& output) {
             const WorkspaceGroup* group = output->group();
             for (size_t row = 0; group != nullptr && row < group->workspaceCount(); ++row) {
               if (group->workspaceAt(row) == workspace) {
                 return true;
               }
             }
             return false;
           });
  }

  Workspace* OverviewStage::preferredWorkspace() const {
    const WorkspaceGroup* group = m_workspaces.groupOn(m_context.scene.outputs.preferred());
    return group != nullptr ? group->active() : nullptr;
  }

  View* OverviewStage::liveTarget() const {
    if (m_spread != nullptr) {
      return m_spread->selected();
    }
    const Workspace* workspace = preferredWorkspace();
    return workspace != nullptr ? workspace->focusedView() : nullptr;
  }

  OverviewCard* OverviewStage::card(const View* view) const {
    for (const auto& output : m_outputs) {
      for (const auto& card : output->cards()) {
        if (&card->view() == view) {
          return card.get();
        }
      }
    }
    return nullptr;
  }

  DesktopOutput& OverviewStage::drawnOn(const OverviewCard& card) const {
    return m_spread != nullptr ? m_spread->landingOutput(card) : card.owner().output();
  }

  wlr_scene_tree* OverviewStage::cardTree(const OutputPresentation& output) const {
    return m_spread != nullptr ? m_spread->cardTree() : output.tree();
  }

  // -: cards

  OverviewCard* OverviewStage::createCard(OutputPresentation& output, View& view, size_t row) {
    // A pinned window shows through the filmstrip itself, and an attached dialog over its parent's card.
    if (!view.mapped()
        || (view.placement().pinned() && m_spread == nullptr)
        || view.attachment().attached()
        || view.role().surface() == nullptr) {
      return nullptr;
    }
    auto card = OverviewCard::create(
        m_context, view,
        {.cards = cardTree(output),
         .miniatures = m_spread != nullptr ? m_spread->miniatureTree(output) : nullptr,
         .clipped = m_spread != nullptr},
        [this, &view] { cardCommitted(view); }
    );
    if (card == nullptr) {
      return nullptr;
    }
    card->setRow(row);
    OverviewCard* created = card.get();
    output.add(std::move(card));
    m_badges.invalidate();
    if (m_spread != nullptr) {
      m_spread->invalidate();
    }
    // Animation schedules the first output frame. The passive card buffers then pace clients from frames where their
    // content was actually sampled.
    m_hooks.drawnWindowsChanged();
    return created;
  }

  void OverviewStage::releaseCard(std::unique_ptr<OverviewCard> card) {
    const View* view = &card->view();
    bool cursorChanged = false;
    if (m_spread != nullptr) {
      cursorChanged = m_spread->drags(*card);
      m_spread->forget(*card);
    }
    if (m_pressedClose == view) {
      m_pressedClose = nullptr;
    }
    if (m_hoveredClose == view) {
      m_hoveredClose = nullptr;
      cursorChanged = true;
    }
    m_badges.invalidate();
    card.reset();
    if (cursorChanged) {
      m_hooks.pointer.cursorChanged();
    }
    m_hooks.drawnWindowsChanged();
  }

  void OverviewStage::addCard(View& view) {
    OutputPresentation* output = on(view.workspace());
    if (output != nullptr && createCard(*output, view, view.workspace()->index()) != nullptr) {
      restack(*output);
    }
  }

  void OverviewStage::dropCard(const View& view) {
    if (const OverviewCard* dropped = card(&view)) {
      releaseCard(dropped->owner().take(*dropped));
    }
  }

  void OverviewStage::rebuildCard(View& view) {
    dropCard(view);
    addCard(view);
    if (OutputPresentation* output = on(view.workspace())) {
      layout(*output);
    }
  }

  void OverviewStage::moveCard(View& view) {
    OutputPresentation* target = on(view.workspace());
    OverviewCard* moved = card(&view);
    if (moved == nullptr) {
      addCard(view);
    } else {
      OutputPresentation& source = moved->owner();
      if (target == nullptr) {
        dropCard(view);
      } else {
        moved->setRow(view.workspace()->index());
        if (&source != target) {
          moved->reparent({
              .cards = cardTree(*target),
              .miniatures = m_spread != nullptr ? m_spread->miniatureTree(*target) : nullptr,
          });
          target->add(source.take(*moved));
          restack(*target);
        }
      }
      if (&source != target) {
        layout(source);
      }
    }
    if (target != nullptr) {
      layout(*target);
    }
  }

  void OverviewStage::snapshotCard(const View& view) {
    const OverviewCard* closing = card(&view);
    auto close = closing != nullptr ? ruledWindowsOut(closing->view().rules().resolved()) : std::nullopt;
    if (!close) {
      return;
    }
    close->overviewCard = true;
    OutputPresentation& owner = closing->owner();
    wlr_box clip{};
    wlr_output_layout_get_box(m_context.scene.outputs.layout(), owner.output().wlr(), &clip);
    auto capture = closing->snapshot(clip, borderColor(*closing, liveTarget()));
    if (!capture) {
      return;
    }
    const bool underOutput = capture->tree->node.parent == owner.tree();
    const CloseSnapshotId id =
        m_context.scene.closeSnapshots.add(&owner.output(), std::move(*capture), std::move(*close));
    if (id != kInvalidCloseSnapshot && underOutput) {
      owner.keepSnapshot(id);
    }
    owner.scheduleFrame();
  }

  void OverviewStage::cardCommitted(const View& view) {
    OverviewCard* committed = card(&view);
    const auto metrics = committed != nullptr ? committed->owner().metrics(m_zoom.scale()) : std::nullopt;
    if (!metrics) {
      return;
    }
    const View* target = liveTarget();
    layoutCard(*committed, *metrics, target);
    if (m_spread != nullptr) {
      m_spread->layoutMiniature(*committed, *metrics, showsFocus(*committed, target));
      scheduleFrames();
    } else {
      committed->owner().scheduleFrame();
    }
  }

  void OverviewStage::restack(OutputPresentation& output) {
    output.restack(cardTree(output), liveTarget(), m_spread != nullptr);
  }

  void OverviewStage::restack() {
    for (const auto& output : m_outputs) {
      restack(*output);
    }
  }

  // -: layout

  CardPose OverviewStage::rowPose(const OverviewCard& card, const PreviewMetrics& metrics) const {
    const double z = metrics.zoom;
    const wlr_box& world = card.view().presentation().box();
    const std::optional<wlr_fbox> held = card.heldBox(z);
    // No clip: cards overhang their preview by design, and the output's overview tree clip is what keeps them off the
    // neighbouring monitor.
    const wlr_fbox presented = held
        ? *held
        : metrics.project(card.view().motion().presentedBox(), card.owner().scroll().current(), card.row());
    return {
        // Chrome and surfaces share the same rounded local size; the tree maps that common geometry onto the
        // pixel-aligned presentation endpoints.
        .box =
            {static_cast<int>(std::lround(presented.x)), static_cast<int>(std::lround(presented.y)),
             std::max(1, static_cast<int>(std::lround(world.width * z))),
             std::max(1, static_cast<int>(std::lround(world.height * z)))},
        .zoom = z,
        .opacity = held ? static_cast<float>(config().appearance.dragOpacity) : 1.0F,
        .shadowAlpha = m_zoom.desktopChromeAlpha(),
        .presented = presented,
    };
  }

  bool OverviewStage::showsFocus(const OverviewCard& card, const View* liveTarget) const {
    return &card.view() == liveTarget && !card.held();
  }

  std::array<float, 4> OverviewStage::borderColor(const OverviewCard& card, const View* liveTarget) const {
    const View& view = card.view();
    const auto& border = view.chrome().decoration().borderColors();
    if (showsFocus(card, liveTarget)) {
      return border.focused;
    }
    const Workspace* workspace = view.workspace();
    if (m_spread != nullptr || workspace == nullptr || workspace->focusedView() != &view || card.held()) {
      return border.unfocused;
    }
    // Other rows mark where focus would land with a weaker mix.
    return mixColor(border.unfocused, border.focused, kLandingTargetBlend);
  }

  void OverviewStage::layoutCard(OverviewCard& card, const PreviewMetrics& metrics, const View* liveTarget) {
    if (!card.drawable(m_spread != nullptr)) {
      card.hide();
      syncEffects(card);
      return;
    }
    const View* view = &card.view();
    card.layout({
        .metrics = metrics,
        .zoom = m_zoom,
        .pose = m_spread != nullptr ? m_spread->pose(card, metrics) : rowPose(card, metrics),
        .output = drawnOn(card),
        .borderColor = borderColor(card, liveTarget),
        .focused = showsFocus(card, liveTarget),
        .spread = m_spread != nullptr,
        .controls = m_spread != nullptr ? m_spread->includes(card) && !m_spread->drags(card) : !card.held(),
        .closeHovered = view == m_hoveredClose,
        .closePressed = view == m_pressedClose || (m_spread != nullptr && m_spread->closePressedOn(card)),
        .shadowPool = m_spread != nullptr ? nullptr : card.owner().tileShadows(),
    });
    syncEffects(card);
  }

  void OverviewStage::layout(OutputPresentation& output) {
    UMBRIEL_ZONE("OverviewStage::layout");
    output.scheduleFrame();
    const auto metrics = output.metrics(m_zoom.scale());
    if (!metrics) {
      if (m_spread != nullptr) {
        m_spread->invalidateTravel();
      }
      return;
    }
    output.layoutBackdrop(*metrics, m_zoom);
    if (m_spread == nullptr) {
      output.layoutRows(*metrics, m_zoom.level());
    }
    const View* target = liveTarget();
    for (const auto& card : output.cards()) {
      layoutCard(*card, *metrics, target);
    }
    if (m_spread != nullptr) {
      // After the cards: each miniature derives from where the layout put its card's surfaces.
      m_spread->layoutOutput(output, *metrics);
      for (const auto& card : output.cards()) {
        m_spread->layoutMiniature(*card, *metrics, showsFocus(*card, target));
      }
    }
  }

  void OverviewStage::rearrange() {
    m_badges.reassign();
    if (m_spread != nullptr && !m_zoom.closing()) {
      m_spread->invalidate();
    }
    layout();
  }

  void OverviewStage::layout() {
    if (m_spread != nullptr) {
      m_spread->beginLayout();
    }
    m_badges.update();
    const SceneUpdateBatch batch(tree()->node);
    for (const auto& output : m_outputs) {
      layout(*output);
    }
    if (m_spread != nullptr) {
      m_spread->finishLayout();
    }
    // Pinned windows get no card in the filmstrip: the real ones fade over it instead of blinking at either end.
    const float chrome = m_zoom.desktopChromeAlpha();
    fadePinned(m_spread != nullptr ? 1.0F : chrome);
    m_context.scene.roots.setEnabled(SceneRoot::Pinned, m_spread == nullptr && chrome > 0.0F);
    m_hooks.windowsHidden();
  }

  void OverviewStage::fadePinned(float alpha) const {
    // A window unpinned while the overview is up becomes a card, so it returns to full opacity underneath.
    for (const auto& view : m_views.all()) {
      view->opacity().setOverviewOpacity(view->placement().pinned() ? alpha : 1.0F);
    }
  }

  void OverviewStage::scheduleFrames() const {
    for (const auto& output : m_outputs) {
      output->scheduleFrame();
    }
  }

  void OverviewStage::syncEffects(OverviewCard& card) {
    const View& view = card.view();
    const Workspace* workspace = view.workspace();
    const bool focused = m_spread != nullptr
        ? &view == m_spread->selected()
        : workspace != nullptr && workspace->focusedView() == &view && !card.held();
    const double scale = m_spread != nullptr ? m_spread->scale(card) : m_zoom.scale();
    card.syncEffects(focused, &drawnOn(card), static_cast<float>(scale));
  }

  void OverviewStage::syncEffects() {
    for (const auto& output : m_outputs) {
      for (const auto& card : output->cards()) {
        syncEffects(*card);
      }
    }
  }

  void OverviewStage::refreshIcons(const View* changed) {
    // Hidden cards and a closing spread too: both can be shown again without another lookup.
    const SceneUpdateBatch batch(tree()->node);
    for (const auto& output : m_outputs) {
      for (const auto& card : output->cards()) {
        if (changed == nullptr || &card->view() == changed) {
          card->controls().refreshIcon();
        }
      }
    }
  }

  double OverviewStage::zoomTravelPixels() const {
    const double span = std::abs(m_zoom.span());
    if (m_spread != nullptr) {
      return m_spread->zoomTravelPixels(span);
    }
    // A point `d` along an output extent `E` sits at `base + d * z`, with `base` centering the preview, so it moves at
    // most E / 2 per unit of zoom. Neighbouring rows add a whole step, E * (1 + gap), but they only show near the open
    // end; a close ends with them off the output.
    const double rowFactor = m_zoom.span() < 0 ? 0.5 : 1.5 + kPreviewRowGapFraction;
    double extent = 0.0;
    for (const auto& output : m_outputs) {
      wlr_box box{};
      wlr_output_layout_get_box(m_context.scene.outputs.layout(), output->output().wlr(), &box);
      extent = std::max(extent, std::max(box.width, box.height) * static_cast<double>(output->output().wlr()->scale));
    }
    // Endpoint alignment can add one physical pixel of travel. Whole pixels per unit keep the spring target (1.0) on
    // the grid finishSpringTail rounds against.
    return std::ceil(span * (1.0 - OverviewZoom::settled()) * extent * rowFactor) + 1.0;
  }

  bool OverviewStage::moveRows(OutputPresentation& output, double row, double velocity) {
    if (m_spread != nullptr) {
      output.scrollTo(row);
      return false;
    }
    // Animations only tick from an output frame; schedule them all so an idle desktop starts both timelines from the
    // same frame.
    if (output.animateTo(row, velocity, m_context.scene.clock.nowMsec())) {
      scheduleFrames();
      return true;
    }
    layout();
    return false;
  }

  // -: close buttons

  void OverviewStage::hoverClose(const View* view) {
    if (view == m_hoveredClose) {
      return;
    }
    m_hoveredClose = view;
    m_hooks.pointer.cursorChanged();
    layout();
  }

  void OverviewStage::pressClose(View* view) {
    m_pressedClose = view;
    layout();
  }

} // namespace umbriel
