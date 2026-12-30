#include "config/config.h"
#include "input/cursor.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {
  namespace {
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
      // Same rule as layoutCard's border ring: fullscreen and edge-maximized windows draw no border.
      const bool decorated = !view.currentFullscreen() && !view.maximizedToEdges();
      return {
          .inner = decorated ? view.decorationBorderWidth() : 0,
          .outer = decorated ? view.decorationOuterBorderWidth() : 0,
          .top = static_cast<double>(view.titleBarHeight()),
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
        const wlr_fbox& from, const wlr_fbox& to, double start, double end, const wlr_box& world,
        const FrameInsets& insets, const PreviewProjection& output
    ) {
      const auto local = [&](double size) { return previewRoundingTravel(size * start, size * end); };
      const auto edge = [&](double a, double b, double offset, double fromExtent, double toExtent, int size) {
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

  wlr_fbox Overview::projectSpreadBox(
      SpreadReflow& reflow, const wlr_fbox& desktop, const wlr_fbox& target, double scale, double progress
  ) {
    // Fitting and alignment are complete, so both paths are linear in their respective progress values.
    m_spreadZoomPixels = std::max(m_spreadZoomPixels, previewEdgeTravel(desktop, target, scale));
    if (reflow.from.width > 0) {
      m_spreadReflowPixels = std::max(m_spreadReflowPixels, previewEdgeTravel(reflow.from, target, scale));
    }
    reflow.current = interpolatePreviewBox(reflow.from, target, progress);
    return interpolatePreviewBox(desktop, reflow.current, m_progress);
  }

  Overview::CardPose Overview::spreadCardPose(Card& card, const PreviewMetrics& metrics, const wlr_box& world) {
    const SpreadBox origin = spreadCardOrigin(card);
    const SpreadBox fitted = card.spread.included ? spreadFit(origin, card.spread.cell) : origin;
    const FrameInsets insets = frameInsets(*card.view);
    const auto content = [&](const SpreadBox& frame) {
      const double scale = frame.width / origin.width;
      return wlr_fbox{
          frame.x + insets.side() * scale, frame.y + (insets.side() + insets.top) * scale,
          (origin.width - 2 * insets.side()) * scale, (origin.height - 2 * insets.side() - insets.top) * scale
      };
    };
    // Gathered cards leave one pixel grid and land on another. Interpolate in layout coordinates.
    const PreviewProjection owner = previewProjection(metrics);
    PreviewProjection landing = owner;
    if (DesktopOutput* destination = cardOutput(card); card.spread.included && destination != card.owner->output) {
      wlr_output_layout_get_box(m_server->desktopOutputs().layout(), destination->wlr(), &landing.outputBox);
      landing.outputScale = destination->wlr()->scale;
      wlr_output_transformed_resolution(destination->wlr(), &landing.outputPixelWidth, &landing.outputPixelHeight);
    }
    // Fit and align only the destination. Retargeting must not snap the previous presentation a second time.
    auto& reflow = card.spread.reflow;
    const double t =
        card.spread.included && reflow.from.width > 0 ? std::clamp(m_spreadReflow.current(), 0.0, 1.0) : 1.0;
    const double fit = fitted.width / origin.width;
    card.spread.fittedScale = std::lerp(card.spread.scaleFrom, fit, t);
    const wlr_fbox desktop = alignPreviewBox(owner, content(origin));
    wlr_fbox presented = desktop;
    if (card.spread.included) {
      const wlr_fbox target = alignPreviewBox(landing, content(fitted));
      presented = projectSpreadBox(reflow, desktop, target, std::max(owner.outputScale, landing.outputScale), t);
      if (m_zoomAnim.animating()) {
        const double travel = m_closing ? frameTravel(target, desktop, fit, 1, world, insets, owner)
                                        : frameTravel(desktop, target, 1, fit, world, insets, landing);
        m_spreadZoomPixels = std::max(m_spreadZoomPixels, travel);
      }
      if (m_spreadReflow.animating() && reflow.from.width > 0) {
        m_spreadReflowPixels = std::max(
            m_spreadReflowPixels, frameTravel(reflow.from, target, card.spread.scaleFrom, fit, world, insets, landing)
        );
      }
    } else {
      reflow.current = desktop;
    }
    const bool dragged = &card == m_spreadDragCard && card.spread.included;
    if (dragged) {
      presented.x += m_spreadDragX - m_pressX;
      presented.y += m_spreadDragY - m_pressY;
    }
    const double z = std::lerp(1.0, card.spread.fittedScale, std::clamp(m_progress, 0.0, 1.0));
    card.spread.scale = z;
    CardPose pose;
    pose.presented = presented;
    pose.box = {
        static_cast<int>(std::lround(presented.x)), static_cast<int>(std::lround(presented.y)),
        std::max(1, static_cast<int>(std::lround(world.width * z))),
        std::max(1, static_cast<int>(std::lround(world.height * z)))
    };
    pose.zoom = z;
    const View* view = card.view;
    // A window not on show at its origin (another workspace, minimized) fades in over the first quarter of its travel.
    const bool hiddenOrigin = view->presentationSuppressed()
        || (!view->pinned() && view->workspace() != nullptr && !view->workspace()->active());
    // A card shows only where its window was on show or where it lands: its owner output, joined by the invoking
    // output when it is gathered there. Without this, a scrolling column parked past its output's edge would start
    // drawn on the neighbouring monitor.
    wlr_box visible = metrics.outputBox;
    if (card.spread.included) {
      pose.opacity = hiddenOrigin ? static_cast<float>(std::clamp(m_progress / kSpreadHiddenFade, 0.0, 1.0)) : 1.0F;
      const wlr_box& output = landing.outputBox;
      const int right = std::max(visible.x + visible.width, output.x + output.width);
      const int bottom = std::max(visible.y + visible.height, output.y + output.height);
      visible.x = std::min(visible.x, output.x);
      visible.y = std::min(visible.y, output.y);
      visible.width = right - visible.x;
      visible.height = bottom - visible.y;
    } else {
      // Left out of the spread: fades in place.
      pose.opacity = hiddenOrigin ? 0.0F : static_cast<float>(std::clamp(1.0 - m_progress, 0.0, 1.0));
    }
    card.spread.clip = visible;
    if (dragged) {
      // Held toward a strip tile, possibly on another output: unclipped, at the drag opacity.
      pose.opacity = static_cast<float>(config().appearance.dragOpacity);
      card.spread.clip.reset();
    }
    pose.shadowAlpha = pose.opacity;
    return pose;
  }

  SpreadBox Overview::spreadInsetBox(const OutputState& state, const PreviewMetrics& metrics) const {
    std::vector<SpreadBox> windowBounds;
    for (const Card* card : m_spreadOrder) {
      if (cardOutput(*card) == state.output) {
        windowBounds.push_back(spreadFit(spreadCardOrigin(*card), card->spread.cell));
      }
    }
    return spreadWallpaperBox(spreadBox(metrics.outputBox), spreadStripLayout(state, metrics).remaining, windowBounds);
  }

  SpreadStrip Overview::spreadStripLayout(const OutputState& state, const PreviewMetrics& metrics) const {
    const WorkspaceGroup* group = groupOn(state.output);
    if (state.strip == nullptr || group == nullptr || metrics.outputBox.height <= 0) {
      return {{}, spreadBox(metrics.usableBox)};
    }
    return spreadStrip(
        spreadBox(metrics.usableBox), static_cast<double>(metrics.outputBox.width) / metrics.outputBox.height,
        group->workspaceCount(), metrics.axis == WorkspaceAxis::Horizontal, config().overview.spread.stripSize
    );
  }

  void Overview::layoutSpreadBackground(OutputState& state, const PreviewMetrics& metrics) {
    const PreviewProjection projection = previewProjection(metrics);
    const SpreadBox desktop = spreadBox(metrics.outputBox);
    const SpreadBox inset = spreadInsetBox(state, metrics);
    const wlr_fbox target = alignPreviewBox(projection, {inset.x, inset.y, inset.width, inset.height});
    const wlr_fbox fullOutput = alignPreviewBox(projection, {desktop.x, desktop.y, desktop.width, desktop.height});
    const double t = state.inset.from.width > 0 ? m_spreadReflow.current() : 1.0;
    const wlr_fbox presented = projectSpreadBox(state.inset, fullOutput, target, projection.outputScale, t);
    const wlr_box full = roundedPreviewBox(presented);
    const int radius = workspaceBackgroundRadius();
    for (size_t index = 0; index < state.workspaceBackgrounds.size(); ++index) {
      const WorkspaceBackground& background = state.workspaceBackgrounds[index];
      if (index != state.activeWorkspaceIndex) {
        wlr_scene_node_set_enabled(&background.tree->node, false);
        continue;
      }
      layoutBackgroundRow(background, metrics, full, radius, true, presented);
    }
  }

  SpreadBox Overview::spreadCardOrigin(const Card& card) const {
    wlr_box output{};
    wlr_output_layout_get_box(m_server->desktopOutputs().layout(), card.owner->output->wlr(), &output);
    const WorkspaceGroup* group = groupOn(card.owner->output);
    const double active = group != nullptr && group->active() != nullptr
        ? static_cast<double>(group->active()->index())
        : static_cast<double>(card.owner->activeWorkspaceIndex);
    // The spread places the whole decorated frame (borders and title bar), so decorations stay inside the grid cell
    // and the wallpaper inset instead of overhanging them. spreadCardPose maps the frame back to the content box.
    const FrameInsets insets = frameInsets(*card.view);
    const wlr_fbox content = card.view->fractionalPresentedBox();
    const SpreadBox frame{
        content.x - insets.side(), content.y - insets.side() - insets.top, content.width + 2 * insets.side(),
        content.height + 2 * insets.side() + insets.top
    };
    return spreadOrigin(
        frame, spreadBox(output), card.view->pinned() ? 0.0 : static_cast<double>(card.workspaceIndex) - active,
        group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal
    );
  }

  void Overview::refreshSpreadLayout() {
    m_spreadLayoutDirty = false;
    // Keyboard navigation can refresh the cells before the next presentation measures their travel.
    m_spreadZoomPixels = m_spreadReflowPixels = std::numeric_limits<double>::infinity();
    m_spreadOrder.clear();
    std::vector<SpreadBox> outputs;
    outputs.reserve(m_outputs.size());
    size_t invoking = m_outputs.size();
    for (const auto& state : m_outputs) {
      state->inset.from = state->inset.current;
      if (state->output == m_spreadOutput) {
        invoking = outputs.size();
      }
      PreviewMetrics metrics;
      outputs.push_back(
          previewMetrics(*state, *m_server, 1.0, metrics) ? spreadStripLayout(*state, metrics).remaining : SpreadBox{}
      );
    }
    std::vector<Card*> cards;
    std::vector<SpreadBox> origins;
    std::vector<size_t> owners;
    const auto& settings = config().overview.spread;
    for (size_t output = 0; output < m_outputs.size(); ++output) {
      const auto& state = m_outputs[output];
      for (const auto& card : state->cards) {
        card->spread.included =
            settings.allWorkspaces || card->view->pinned() || card->workspaceIndex == state->activeWorkspaceIndex;
        if (!card->spread.included) {
          continue;
        }
        cards.push_back(card.get());
        origins.push_back(spreadCardOrigin(*card));
        owners.push_back(output);
      }
    }
    const SpreadLayout layout = spreadLayoutOnOutputs(outputs, origins, owners, invoking, settings.allOutputs);
    for (size_t index = 0; index < cards.size() && index < layout.cells.size(); ++index) {
      auto& spread = cards[index]->spread;
      spread.reflow.from = spread.reflow.current;
      spread.scaleFrom = spread.fittedScale;
      spread.cell = layout.cells[index];
    }
    m_spreadReflow.snap(1.0);
    if (m_progress >= 1.0 && !m_closing && config().animation.enabled && config().animation.overview.enabled) {
      m_spreadReflow.snap(0.0);
      m_spreadReflow.retarget(1.0, config().animation.overview.durationMs, config().animation.overview.curve);
      scheduleFrames();
    }
    for (const size_t index : layout.order) {
      m_spreadOrder.push_back(cards[index]);
    }
    m_spreadColumns = layout.columns;
    if (std::ranges::none_of(cards, [this](const Card* card) { return card->view == m_spreadSelected; })) {
      View* nextSelected = m_spreadOrder.empty() ? nullptr : m_spreadOrder.front()->view;
      if (nextSelected != m_spreadSelected) {
        m_spreadSelected = nextSelected;
        for (const auto& state : m_outputs) {
          restackCards(*state);
        }
      }
    }
  }

  void Overview::selectSpreadCard(Card* card) {
    if (card == nullptr || card->view == m_spreadSelected) {
      return;
    }
    m_spreadSelected = card->view;
    // Selection is local to the overview. Do not activate a workspace or send client focus while browsing cards.
    clearShortcutInput();
    for (const auto& state : m_outputs) {
      restackCards(*state);
    }
    applyProgress();
  }

  bool Overview::handleSpreadButton(uint32_t button, bool pressed, double lx, double ly) {
    if (!interactive()) {
      return true;
    }
    if (m_spreadLayoutDirty) {
      refreshSpreadLayout();
    }
    if (!pressed && m_spreadDragCard != nullptr) {
      // A drag release never reaches the click path below, which would activate the card.
      if (button == BTN_LEFT) {
        m_pressCard = nullptr;
        m_spreadClosePressed = false;
        m_spreadBackgroundPressed = false;
        m_stripPressWorkspace = nullptr;
        endSpreadDrag(stripTileAt(lx, ly));
      }
      return true;
    }
    Card* closeTarget = closeButtonAt(lx, ly);
    const bool closeHit = closeTarget != nullptr;
    Card* hit = closeHit ? closeTarget : cardAt(lx, ly);
    // Cards draw above the strip, so they win the hit.
    Workspace* tile = hit == nullptr ? stripTileAt(lx, ly) : nullptr;
    if (button != BTN_LEFT && button != BTN_MIDDLE) {
      return true;
    }
    if (pressed) {
      m_pressCard = hit;
      m_pressX = lx;
      m_pressY = ly;
      m_stripPressWorkspace = button == BTN_LEFT ? tile : nullptr;
      m_spreadClosePressed = closeHit || button == BTN_MIDDLE;
      m_spreadBackgroundPressed = hit == nullptr && tile == nullptr && button == BTN_LEFT;
      selectSpreadCard(hit);
      applyProgress();
      return true;
    }
    Card* card = m_pressCard;
    const bool closePressed = m_spreadClosePressed;
    const bool backgroundPressed = m_spreadBackgroundPressed;
    Workspace* pressedTile = std::exchange(m_stripPressWorkspace, nullptr);
    m_pressCard = nullptr;
    m_spreadClosePressed = false;
    m_spreadBackgroundPressed = false;
    applyProgress();
    if (card != nullptr && card == hit && card->view->mapped()) {
      if (closePressed && (closeHit || button == BTN_MIDDLE)) {
        card->view->requestClose();
      } else if (!closePressed && !closeHit && button == BTN_LEFT) {
        closeToWorkspace(card->view->workspace(), card->view, true);
      }
    } else if (backgroundPressed && hit == nullptr && button == BTN_LEFT) {
      beginClose(nullptr);
    } else if (pressedTile != nullptr && pressedTile == tile && button == BTN_LEFT) {
      // `tile` comes from the live group, so the match also proves the row is still there.
      closeToWorkspace(pressedTile, pressedTile->focusedView());
    }
    return true;
  }

  void Overview::endSpreadDrag(Workspace* target) {
    Card* card = std::exchange(m_spreadDragCard, nullptr);
    m_server->cursor()->refreshInteractiveCursor();
    // The drop target ring goes with the drag; the next pointer motion brings back a hover ring.
    m_stripHover = nullptr;
    if (card == nullptr) {
      return;
    }
    const wlr_fbox released = card->presentedBox;
    const double releasedScale = card->spread.scale;
    View* view = card->view;
    if (target != nullptr && view->mapped() && view->workspace() != nullptr && view->workspace() != target) {
      moveWindowToWorkspace(*view, *target, /*follow=*/false, *m_server->scratchpadManager(), m_server->focus());
    }
    // A fresh layout restarts the reflow; the card then glides from where it was let go into its cell.
    refreshSpreadLayout();
    // The move can rebuild the card (a window pinned mid-drag is re-carded), so look it up again.
    if (Card* landed = findCard(view); landed != nullptr && landed->spread.included) {
      landed->spread.reflow.from = released;
      landed->spread.scaleFrom = releasedScale;
    }
    applyProgress();
  }

  bool Overview::handleSpreadKey(uint32_t keysym) {
    if (m_spreadLayoutDirty) {
      refreshSpreadLayout();
    }
    if (keysym == XKB_KEY_Escape) {
      beginClose(nullptr);
      return true;
    }
    if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
      if (m_spreadSelected != nullptr) {
        closeToWorkspace(m_spreadSelected->workspace(), m_spreadSelected, true);
      } else {
        close();
      }
      return true;
    }
    if (keysym == XKB_KEY_Delete) {
      if (m_spreadSelected != nullptr) {
        m_spreadSelected->requestClose();
      }
      return true;
    }
    const bool horizontal =
        keysym == XKB_KEY_Left || keysym == XKB_KEY_Right || keysym == XKB_KEY_Tab || keysym == XKB_KEY_ISO_Left_Tab;
    const bool vertical = keysym == XKB_KEY_Up || keysym == XKB_KEY_Down;
    if (!horizontal && !vertical) {
      return false;
    }
    if (m_spreadOrder.empty() || m_spreadColumns == 0) {
      return true;
    }
    const bool backwards = keysym == XKB_KEY_Left || keysym == XKB_KEY_Up || keysym == XKB_KEY_ISO_Left_Tab;
    const auto current =
        std::ranges::find_if(m_spreadOrder, [this](const Card* card) { return card->view == m_spreadSelected; });
    const size_t index = current != m_spreadOrder.end() ? static_cast<size_t>(current - m_spreadOrder.begin()) : 0;
    const size_t count = m_spreadOrder.size();
    if (!config().overview.spread.allOutputs && keysym != XKB_KEY_Tab && keysym != XKB_KEY_ISO_Left_Tab) {
      std::vector<SpreadBox> cells;
      cells.reserve(count);
      for (const Card* card : m_spreadOrder) {
        cells.push_back(card->spread.cell);
      }
      const int direction = backwards ? -1 : 1;
      const size_t next = spreadNeighbor(cells, index, horizontal ? direction : 0, vertical ? direction : 0);
      selectSpreadCard(m_spreadOrder[next]);
      return true;
    }
    size_t next = backwards ? (index + count - 1) % count : (index + 1) % count;
    if (vertical) {
      const size_t rows = (count + m_spreadColumns - 1) / m_spreadColumns;
      const size_t row = index / m_spreadColumns;
      const size_t nextRow = backwards ? (row + rows - 1) % rows : (row + 1) % rows;
      const SpreadBox& origin = m_spreadOrder[index]->spread.cell;
      double distance = std::numeric_limits<double>::infinity();
      for (size_t i = nextRow * m_spreadColumns; i < std::min(count, (nextRow + 1) * m_spreadColumns); ++i) {
        const SpreadBox& candidate = m_spreadOrder[i]->spread.cell;
        const double dx = std::abs(candidate.x + candidate.width / 2 - origin.x - origin.width / 2);
        if (dx < distance) {
          distance = dx;
          next = i;
        }
      }
    }
    selectSpreadCard(m_spreadOrder[next]);
    return true;
  }

} // namespace umbriel
