#include "overview/spread.h"

#include "config/config.h"
#include "core/drag_threshold.h"
#include "overview/card.h"
#include "overview/hooks.h"
#include "overview/output_presentation.h"
#include "overview/preview_hits.h"
#include "overview/stage.h"
#include "overview/workspace_strip.h"
#include "overview/zoom.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <linux/input-event-codes.h>
#include <utility>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {
  namespace {
    // Progress over which a window hidden at its origin fades in.
    constexpr double kHiddenFade = 0.25;

    // Decorations a card draws around its content box, in logical pixels at full size.
    struct FrameInsets {
      int inner = 0;
      int outer = 0;
      double top = 0; // title bar, above the top border

      double side() const { return inner + outer; }
      double scaledSide(double scale) const {
        const auto width = [scale](int value) { return value > 0 ? std::max(1.0, std::round(value * scale)) : 0.0; };
        return width(inner) + width(outer);
      }
    };

    FrameInsets frameInsets(const View& view) {
      // Same rule as the card's border ring: fullscreen and edge-maximized windows draw no border.
      const bool decorated = !view.role().currentFullscreen() && !view.maximize().toEdges();
      return {
          .inner = decorated ? view.chrome().decoration().borderWidth() : 0,
          .outer = decorated ? view.chrome().decoration().outerBorderWidth() : 0,
          .top = static_cast<double>(view.chrome().titleBarHeight()),
      };
    }

    SpreadBox spreadBox(const wlr_box& box) {
      return {
          static_cast<double>(box.x), static_cast<double>(box.y), static_cast<double>(box.width),
          static_cast<double>(box.height)
      };
    }

    // The frame is laid out at an integer local size before the card transform is applied. Check
    // both that rounding and the physical edges extending beyond the aligned content rectangle.
    double frameTravel(
        const wlr_fbox& from, const wlr_fbox& to, std::pair<double, double> scales, const wlr_box& world,
        const FrameInsets& insets, const PreviewProjection& output
    ) {
      const auto [start, end] = scales;
      const auto local = [&, start, end](double size) { return previewRoundingTravel(size * start, size * end); };
      const auto edge = [&, end](double a, double b, double offset, double fromExtent, double toExtent, int size) {
        const double shift = offset / std::max(1.0, std::round(size * end));
        return previewRoundingTravel(
            (a + shift * fromExtent) * output.outputScale, (b + shift * toExtent) * output.outputScale
        );
      };
      const double x = from.x - output.outputBox.x;
      const double y = from.y - output.outputBox.y;
      const double tx = to.x - output.outputBox.x;
      const double ty = to.y - output.outputBox.y;
      const double side = insets.scaledSide(end);
      const double top = side + std::round(insets.top * end);
      return std::max({
          local(world.width),
          local(world.height),
          local(insets.inner),
          local(insets.outer),
          local(insets.top),
          edge(x, tx, -side, from.width, to.width, world.width),
          edge(x + from.width, tx + to.width, side, from.width, to.width, world.width),
          edge(y, ty, -top, from.height, to.height, world.height),
          edge(y + from.height, ty + to.height, side, from.height, to.height, world.height),
      });
    }
  } // namespace

  Spread::Spread(
      OverviewStage& stage, FocusManager& focus, ScratchpadManager& scratchpads, const OverviewHooks& hooks,
      DesktopOutput& invoking
  )
      : m_stage(stage), m_focus(focus), m_scratchpads(scratchpads), m_hooks(hooks), m_invoking(invoking),
        m_tree(wlr_scene_tree_create(stage.tree())) {}

  Spread::~Spread() {
    m_outputs.clear();
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void Spread::raiseCards() const { wlr_scene_node_raise_to_top(&m_tree->node); }

  void Spread::addOutput(OutputPresentation& output) {
    std::unique_ptr<WorkspaceStrip> strip;
    if (config().overview.spread.workspaceStrip) {
      strip = std::make_unique<WorkspaceStrip>(output.tree(), output.backdropNode(), output.desktop());
    }
    m_outputs.push_back({.output = &output, .inset = {}, .strip = std::move(strip)});
  }

  const Spread::OutputSpread& Spread::spreadOn(const OutputPresentation& output) const {
    return *std::ranges::find(m_outputs, &output, &OutputSpread::output);
  }

  Spread::OutputSpread& Spread::spreadOn(const OutputPresentation& output) {
    return *std::ranges::find(m_outputs, &output, &OutputSpread::output);
  }

  wlr_scene_tree* Spread::miniatureTree(const OutputPresentation& output) const {
    const auto& strip = spreadOn(output).strip;
    return strip != nullptr ? strip->miniatures() : nullptr;
  }

  void Spread::forget(const OverviewCard& card) {
    std::erase(m_order, &card);
    m_slots.erase(&card);
    if (m_selected == &card.view()) {
      m_selected = nullptr;
    }
    // A card rebuilt under a held press (the window pinned mid-press) must not leave the press or drag behind.
    if (m_pressCard == &card) {
      m_pressCard = nullptr;
    }
    if (m_dragCard == &card) {
      m_dragCard = nullptr;
    }
    m_dirty = true;
  }

  bool Spread::includes(const OverviewCard& card) const {
    const auto slot = m_slots.find(&card);
    return slot == m_slots.end() || slot->second.included;
  }

  double Spread::scale(const OverviewCard& card) const {
    const auto slot = m_slots.find(&card);
    return slot != m_slots.end() ? slot->second.scale : 1.0;
  }

  DesktopOutput& Spread::landingOutput(const OverviewCard& card) const {
    return config().overview.spread.allOutputs ? m_invoking : card.owner().output();
  }

  bool Spread::pressed() const {
    return m_dragCard != nullptr
        || m_pressCard != nullptr
        || m_pressWorkspace != nullptr
        || m_closePressed
        || m_backgroundPressed;
  }

  void Spread::dropPresses() {
    m_pressCard = nullptr;
    m_pressWorkspace = nullptr;
    m_closePressed = false;
    m_backgroundPressed = false;
  }

  // -: layout

  void Spread::invalidateTravel() { m_zoomPixels = m_reflowPixels = std::numeric_limits<double>::infinity(); }

  void Spread::beginLayout() {
    if (m_dirty) {
      arrange();
    }
    m_zoomPixels = 0;
    m_reflowPixels = 0;
  }

  void Spread::finishLayout() {
    // Only a complete layout can establish a no-op, including for non-spring curves.
    if (m_reflow.animating() && m_reflowPixels == 0.0) {
      m_reflow.snap(1.0);
    }
  }

  void Spread::finishSpringTail() { m_reflow.finishQuantizedSpringTail(std::max(1.0, std::ceil(m_reflowPixels))); }

  double Spread::zoomTravelPixels(double span) const {
    // The tint and strip fade even without moving cards. At the closed end, hidden windows fade faster.
    const double alphaSteps = AnimatedValue::kAlphaQuantizationSteps / (m_stage.zoom().closing() ? kHiddenFade : 1.0);
    return std::max(1.0, std::ceil(span * std::max(m_zoomPixels, alphaSteps)));
  }

  wlr_fbox
  Spread::project(Reflow& reflow, const wlr_fbox& desktop, const wlr_fbox& target, double scale, double progress) {
    // Fitting and alignment are complete, so both paths are linear in their respective progress values.
    m_zoomPixels = std::max(m_zoomPixels, previewEdgeTravel(desktop, target, scale));
    if (reflow.from.width > 0) {
      m_reflowPixels = std::max(m_reflowPixels, previewEdgeTravel(reflow.from, target, scale));
    }
    reflow.current = interpolatePreviewBox(reflow.from, target, progress);
    return interpolatePreviewBox(desktop, reflow.current, m_stage.zoom().progress());
  }

  CardPose Spread::pose(OverviewCard& card, const PreviewMetrics& metrics) {
    const OverviewZoom& zoom = m_stage.zoom();
    const View& view = card.view();
    const wlr_box& world = view.presentation().box();
    Slot& slot = m_slots[&card];
    const SpreadBox origin = cardOrigin(card);
    const SpreadBox fitted = slot.included ? spreadFit(origin, slot.cell) : origin;
    const FrameInsets insets = frameInsets(view);
    const auto content = [&](const SpreadBox& frame) {
      const double scale = frame.width / origin.width;
      return wlr_fbox{
          frame.x + insets.side() * scale, frame.y + (insets.side() + insets.top) * scale,
          (origin.width - 2 * insets.side()) * scale, (origin.height - 2 * insets.side() - insets.top) * scale
      };
    };
    // Gathered cards leave one pixel grid and land on another. Interpolate in layout coordinates.
    const PreviewProjection owner = metrics.projection();
    PreviewProjection landing = owner;
    if (DesktopOutput& destination = landingOutput(card); slot.included && &destination != &card.owner().output()) {
      wlr_output_layout_get_box(m_stage.scene().outputs.layout(), destination.wlr(), &landing.outputBox);
      landing.outputScale = destination.wlr()->scale;
      wlr_output_transformed_resolution(destination.wlr(), &landing.outputPixelWidth, &landing.outputPixelHeight);
    }
    // Fit and align only the destination. Retargeting must not snap the previous presentation a second time.
    Reflow& reflow = slot.reflow;
    const double t = slot.included && reflow.from.width > 0 ? std::clamp(m_reflow.current(), 0.0, 1.0) : 1.0;
    const double fit = fitted.width / origin.width;
    slot.fittedScale = std::lerp(slot.scaleFrom, fit, t);
    const wlr_fbox desktop = alignPreviewBox(owner, content(origin));
    wlr_fbox presented = desktop;
    if (slot.included) {
      const wlr_fbox target = alignPreviewBox(landing, content(fitted));
      presented = project(reflow, desktop, target, std::max(owner.outputScale, landing.outputScale), t);
      if (zoom.motion().animating()) {
        const double travel = zoom.closing() ? frameTravel(target, desktop, {fit, 1}, world, insets, owner)
                                             : frameTravel(desktop, target, {1, fit}, world, insets, landing);
        m_zoomPixels = std::max(m_zoomPixels, travel);
      }
      if (m_reflow.animating() && reflow.from.width > 0) {
        m_reflowPixels =
            std::max(m_reflowPixels, frameTravel(reflow.from, target, {slot.scaleFrom, fit}, world, insets, landing));
      }
    } else {
      reflow.current = desktop;
    }
    const bool dragged = drags(card) && slot.included;
    if (dragged) {
      presented.x += m_dragX - m_pressX;
      presented.y += m_dragY - m_pressY;
    }
    const double z = std::lerp(1.0, slot.fittedScale, zoom.level());
    slot.scale = z;
    CardPose pose;
    pose.presented = presented;
    pose.box = {
        static_cast<int>(std::lround(presented.x)), static_cast<int>(std::lround(presented.y)),
        std::max(1, static_cast<int>(std::lround(world.width * z))),
        std::max(1, static_cast<int>(std::lround(world.height * z)))
    };
    pose.zoom = z;
    // A window not on show at its origin (another workspace, minimized) fades in over the first quarter of its travel.
    const bool hiddenOrigin = view.presentationSuppressed()
        || (!view.placement().pinned() && view.workspace() != nullptr && !view.workspace()->active());
    // A card shows only where its window was on show or where it lands: its owner output, joined by the invoking
    // output when it is gathered there. Without this, a scrolling column parked past its output's edge would start
    // drawn on the neighbouring monitor.
    wlr_box visible = metrics.outputBox;
    if (slot.included) {
      pose.opacity = hiddenOrigin ? static_cast<float>(std::clamp(zoom.progress() / kHiddenFade, 0.0, 1.0)) : 1.0F;
      const wlr_box& output = landing.outputBox;
      const int right = std::max(visible.x + visible.width, output.x + output.width);
      const int bottom = std::max(visible.y + visible.height, output.y + output.height);
      visible.x = std::min(visible.x, output.x);
      visible.y = std::min(visible.y, output.y);
      visible.width = right - visible.x;
      visible.height = bottom - visible.y;
    } else {
      // Left out of the spread: fades in place.
      pose.opacity = hiddenOrigin ? 0.0F : static_cast<float>(1.0 - zoom.level());
    }
    if (dragged) {
      // Held toward a strip tile, possibly on another output: unclipped, at the drag opacity.
      pose.opacity = static_cast<float>(config().appearance.dragOpacity);
      card.setClip(std::nullopt);
    } else {
      card.setClip(visible);
    }
    pose.shadowAlpha = pose.opacity;
    return pose;
  }

  SpreadBox Spread::insetBox(const OutputSpread& spread, const PreviewMetrics& metrics) const {
    std::vector<SpreadBox> windowBounds;
    for (const OverviewCard* card : m_order) {
      if (&landingOutput(*card) == &spread.output->output()) {
        windowBounds.push_back(spreadFit(cardOrigin(*card), m_slots.at(card).cell));
      }
    }
    return spreadWallpaperBox(spreadBox(metrics.outputBox), stripLayout(spread, metrics).remaining, windowBounds);
  }

  SpreadStrip Spread::stripLayout(const OutputSpread& spread, const PreviewMetrics& metrics) const {
    const WorkspaceGroup* group = spread.output->group();
    if (spread.strip == nullptr
        || spread.strip->miniatures() == nullptr
        || group == nullptr
        || metrics.outputBox.height <= 0) {
      return {{}, spreadBox(metrics.usableBox)};
    }
    return spreadStrip(
        spreadBox(metrics.usableBox), static_cast<double>(metrics.outputBox.width) / metrics.outputBox.height,
        group->workspaceCount(), metrics.horizontal(), config().overview.spread.stripSize
    );
  }

  void Spread::layoutOutput(OutputPresentation& output, const PreviewMetrics& metrics) {
    OutputSpread& spread = spreadOn(output);
    const double level = m_stage.zoom().level();
    if (const WorkspaceGroup* group = output.group(); spread.strip != nullptr && group != nullptr) {
      spread.strip->layout(metrics, stripLayout(spread, metrics), *group, level, m_hoverWorkspace);
    }
    const PreviewProjection projection = metrics.projection();
    const SpreadBox desktop = spreadBox(metrics.outputBox);
    const SpreadBox inset = insetBox(spread, metrics);
    const wlr_fbox target = alignPreviewBox(projection, {inset.x, inset.y, inset.width, inset.height});
    const wlr_fbox full = alignPreviewBox(projection, {desktop.x, desktop.y, desktop.width, desktop.height});
    const double t = spread.inset.from.width > 0 ? m_reflow.current() : 1.0;
    output.layoutInset(metrics, project(spread.inset, full, target, projection.outputScale, t), level);
  }

  void Spread::layoutMiniature(OverviewCard& card, const PreviewMetrics& metrics, bool focused) const {
    CardMiniature* miniature = card.miniature();
    if (miniature == nullptr) {
      return;
    }
    const auto& strip = spreadOn(card.owner()).strip;
    const auto thumb = strip != nullptr ? strip->thumbOf(card.row()) : std::nullopt;
    if (!thumb) {
      miniature->hide();
      return;
    }
    miniature->present(
        card,
        {.thumb = *thumb,
         .output = metrics.outputBox,
         .outputScale = metrics.outputScale,
         .alpha = static_cast<float>(m_stage.zoom().level())},
        focused ? 0.0F : static_cast<float>(ruledDimUnfocused(card.view().rules().resolved()).dim)
    );
  }

  SpreadBox Spread::cardOrigin(const OverviewCard& card) const {
    const OutputPresentation& owner = card.owner();
    const View& view = card.view();
    wlr_box output{};
    wlr_output_layout_get_box(m_stage.scene().outputs.layout(), owner.output().wlr(), &output);
    const WorkspaceGroup* group = owner.group();
    const size_t active = group != nullptr && group->active() != nullptr ? group->active()->index() : owner.activeRow();
    // The spread places the whole decorated frame (borders and title bar), so decorations stay inside the grid cell
    // and the wallpaper inset instead of overhanging them. pose() maps the frame back to the content box.
    const FrameInsets insets = frameInsets(view);
    const wlr_fbox content = view.motion().presentedBox();
    const SpreadBox frame{
        content.x - insets.side(), content.y - insets.side() - insets.top, content.width + 2 * insets.side(),
        content.height + 2 * insets.side() + insets.top
    };
    return spreadOrigin(
        frame, spreadBox(output),
        view.placement().pinned() ? 0.0 : static_cast<double>(card.row()) - static_cast<double>(active),
        group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal
    );
  }

  void Spread::arrange() {
    m_dirty = false;
    // Keyboard navigation can refresh the cells before the next presentation measures their travel.
    invalidateTravel();
    std::vector<SpreadBox> outputs;
    std::vector<OverviewCard*> cards;
    std::vector<SpreadBox> origins;
    std::vector<size_t> owners;
    outputs.reserve(m_outputs.size());
    size_t invoking = m_outputs.size();
    const auto& settings = config().overview.spread;
    for (OutputSpread& spread : m_outputs) {
      const size_t index = outputs.size();
      const OutputPresentation& output = *spread.output;
      spread.inset.from = spread.inset.current;
      if (&output.output() == &m_invoking) {
        invoking = index;
      }
      const auto metrics = output.metrics(1.0);
      outputs.push_back(metrics ? stripLayout(spread, *metrics).remaining : SpreadBox{});
      for (const auto& card : output.cards()) {
        Slot& slot = m_slots[card.get()];
        slot.included =
            settings.allWorkspaces || card->view().placement().pinned() || card->row() == output.activeRow();
        if (slot.included) {
          cards.push_back(card.get());
          origins.push_back(cardOrigin(*card));
          owners.push_back(index);
        }
      }
    }
    const SpreadLayout layout = spreadLayoutOnOutputs(outputs, origins, owners, invoking, settings.allOutputs);
    for (size_t index = 0; index < cards.size() && index < layout.cells.size(); ++index) {
      Slot& slot = m_slots[cards[index]];
      slot.reflow.from = slot.reflow.current;
      slot.scaleFrom = slot.fittedScale;
      slot.cell = layout.cells[index];
    }
    m_reflow.snap(1.0);
    const OverviewZoom& zoom = m_stage.zoom();
    const auto& animation = config().animation;
    if (zoom.progress() >= 1.0 && !zoom.closing() && animation.enabled && animation.overview.enabled) {
      m_reflow.snap(0.0);
      m_reflow.retarget(1.0, animation.overview.durationMs, animation.overview.curve);
      m_stage.scheduleFrames();
    }
    m_order.clear();
    for (const size_t index : layout.order) {
      m_order.push_back(cards[index]);
    }
    m_columns = layout.columns;
    if (std::ranges::none_of(cards, [this](const OverviewCard* card) { return &card->view() == m_selected; })) {
      View* next = m_order.empty() ? nullptr : &m_order.front()->view();
      if (next != m_selected) {
        m_selected = next;
        m_stage.restack();
      }
    }
  }

  // -: input

  void Spread::select(OverviewCard* card) {
    if (card == nullptr || &card->view() == m_selected) {
      return;
    }
    // Selection is local to the overview. Do not activate a workspace or send client focus while browsing cards.
    m_selected = &card->view();
    m_stage.badges().clearTyped();
    m_stage.restack();
    m_stage.layout();
  }

  Workspace* Spread::stripTileAt(double lx, double ly) const {
    for (const OutputSpread& spread : m_outputs) {
      if (Workspace* workspace = spread.strip != nullptr ? spread.strip->workspaceAt(lx, ly) : nullptr) {
        return workspace;
      }
    }
    return nullptr;
  }

  std::optional<OverviewLanding> Spread::handleButton(uint32_t button, bool pressed, double lx, double ly) {
    if (m_dirty) {
      arrange();
    }
    if (!pressed && m_dragCard != nullptr) {
      // A drag release never reaches the click path below, which would activate the card.
      if (button == BTN_LEFT) {
        dropPresses();
        endDrag(stripTileAt(lx, ly));
      }
      return std::nullopt;
    }
    if (button != BTN_LEFT && button != BTN_MIDDLE) {
      return std::nullopt;
    }
    OverviewCard* closeTarget = closeButtonAt(m_stage, lx, ly);
    const bool closeHit = closeTarget != nullptr;
    OverviewCard* hit = closeHit ? closeTarget : cardAt(m_stage, lx, ly);
    // Cards draw above the strip, so they win the hit.
    Workspace* tile = hit == nullptr ? stripTileAt(lx, ly) : nullptr;
    if (pressed) {
      m_pressCard = hit;
      m_pressX = lx;
      m_pressY = ly;
      m_pressWorkspace = button == BTN_LEFT ? tile : nullptr;
      m_closePressed = closeHit || button == BTN_MIDDLE;
      m_backgroundPressed = hit == nullptr && tile == nullptr && button == BTN_LEFT;
      select(hit);
      m_stage.layout();
      return std::nullopt;
    }
    const OverviewCard* card = m_pressCard;
    const bool closePressed = m_closePressed;
    const bool backgroundPressed = m_backgroundPressed;
    const Workspace* pressedTile = m_pressWorkspace;
    dropPresses();
    m_stage.layout();
    if (card != nullptr && card == hit && card->view().mapped()) {
      if (closePressed && (closeHit || button == BTN_MIDDLE)) {
        card->view().role().close();
      } else if (!closePressed && !closeHit && button == BTN_LEFT) {
        return OverviewLanding{card->view().workspace(), &card->view(), true};
      }
    } else if (backgroundPressed && hit == nullptr && button == BTN_LEFT) {
      return OverviewLanding{};
    } else if (tile != nullptr && pressedTile == tile && button == BTN_LEFT) {
      // `tile` comes from the live group, so the match also proves the row is still there.
      return OverviewLanding{tile, tile->focusedView(), false};
    }
    return std::nullopt;
  }

  void Spread::handleMotion(double lx, double ly, bool moved) {
    if (m_dragCard == nullptr
        && m_pressCard != nullptr
        && !m_closePressed
        && config().overview.spread.workspaceStrip
        && !m_pressCard->view().placement().pinned()
        && !m_pressCard->view().rules().resolved().blockMove.value_or(false)
        && std::hypot(lx - m_pressX, ly - m_pressY) >= kDragThreshold) {
      m_dragCard = m_pressCard;
      m_hooks.pointer.cursorChanged();
      wlr_scene_node_raise_to_top(m_dragCard->node());
    }
    if (m_dragCard != nullptr) {
      m_dragX = lx;
      m_dragY = ly;
      m_hoverWorkspace = stripTileAt(lx, ly);
      m_stage.layout();
      return;
    }
    if (!moved) {
      return;
    }
    if (Workspace* tile = stripTileAt(lx, ly); tile != m_hoverWorkspace) {
      m_hoverWorkspace = tile;
      m_stage.layout();
    }
    select(cardAt(m_stage, lx, ly));
  }

  void Spread::endDrag(Workspace* target) {
    OverviewCard* card = std::exchange(m_dragCard, nullptr);
    m_hooks.pointer.cursorChanged();
    // The drop target ring goes with the drag; the next pointer motion brings back a hover ring.
    m_hoverWorkspace = nullptr;
    if (card == nullptr) {
      return;
    }
    const wlr_fbox released = card->presentedBox();
    const double releasedScale = scale(*card);
    View& view = card->view();
    if (target != nullptr && view.mapped() && view.workspace() != nullptr && view.workspace() != target) {
      moveWindowToWorkspace(view, *target, /*follow=*/false, m_scratchpads, m_focus);
    }
    // A fresh layout restarts the reflow; the card then glides from where it was let go into its cell.
    arrange();
    // The move can rebuild the card (a window pinned mid-drag is re-carded), so look it up again.
    if (const OverviewCard* landed = m_stage.card(&view); landed != nullptr && includes(*landed)) {
      Slot& slot = m_slots[landed];
      slot.reflow.from = released;
      slot.scaleFrom = releasedScale;
    }
    m_stage.layout();
  }

  OverviewKeyResult Spread::handleKey(uint32_t keysym) {
    if (m_dirty) {
      arrange();
    }
    switch (keysym) {
    case XKB_KEY_Escape:
      return {.handled = true, .landing = OverviewLanding{}};
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      return {
          .handled = true,
          .landing =
              m_selected != nullptr ? OverviewLanding{m_selected->workspace(), m_selected, true} : OverviewLanding{},
      };
    case XKB_KEY_Delete:
      if (m_selected != nullptr) {
        m_selected->role().close();
      }
      return {.handled = true};
    case XKB_KEY_Left:
    case XKB_KEY_Right:
    case XKB_KEY_Up:
    case XKB_KEY_Down:
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
      step(keysym);
      return {.handled = true};
    default:
      return {};
    }
  }

  void Spread::step(uint32_t keysym) {
    if (m_order.empty() || m_columns == 0) {
      return;
    }
    const bool vertical = keysym == XKB_KEY_Up || keysym == XKB_KEY_Down;
    const bool tab = keysym == XKB_KEY_Tab || keysym == XKB_KEY_ISO_Left_Tab;
    const bool backwards = keysym == XKB_KEY_Left || keysym == XKB_KEY_Up || keysym == XKB_KEY_ISO_Left_Tab;
    const auto current =
        std::ranges::find_if(m_order, [this](const OverviewCard* card) { return &card->view() == m_selected; });
    const size_t index = current != m_order.end() ? static_cast<size_t>(current - m_order.begin()) : 0;
    const size_t count = m_order.size();
    if (!config().overview.spread.allOutputs && !tab) {
      std::vector<SpreadBox> cells;
      cells.reserve(count);
      for (const OverviewCard* card : m_order) {
        cells.push_back(m_slots.at(card).cell);
      }
      const int direction = backwards ? -1 : 1;
      select(m_order[spreadNeighbor(cells, index, vertical ? 0 : direction, vertical ? direction : 0)]);
      return;
    }
    size_t next = backwards ? (index + count - 1) % count : (index + 1) % count;
    if (vertical) {
      const size_t rows = (count + m_columns - 1) / m_columns;
      const size_t row = index / m_columns;
      const size_t nextRow = backwards ? (row + rows - 1) % rows : (row + 1) % rows;
      const SpreadBox& origin = m_slots.at(m_order[index]).cell;
      double distance = std::numeric_limits<double>::infinity();
      for (size_t i = nextRow * m_columns; i < std::min(count, (nextRow + 1) * m_columns); ++i) {
        const SpreadBox& candidate = m_slots.at(m_order[i]).cell;
        const double dx = std::abs(candidate.x + candidate.width / 2 - origin.x - origin.width / 2);
        if (dx < distance) {
          distance = dx;
          next = i;
        }
      }
    }
    select(m_order[next]);
  }

} // namespace umbriel
