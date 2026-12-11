#include "config/config.h"
#include "input/cursor.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/actions.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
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
      double side = 0;
      double top = 0; // title bar, above the top border
    };

    FrameInsets frameInsets(const View& view) {
      // Same rule as layoutCard's border ring: fullscreen and edge-maximized windows draw no border.
      const int border = view.decorationBorderWidth() + view.decorationOuterBorderWidth();
      const bool decorated = border > 0 && !view.currentFullscreen() && !view.maximizedToEdges();
      return {.side = decorated ? static_cast<double>(border) : 0.0, .top = static_cast<double>(view.titleBarHeight())};
    }

    SpreadBox spreadBox(const wlr_box& box) {
      return {
          static_cast<double>(box.x), static_cast<double>(box.y), static_cast<double>(box.width),
          static_cast<double>(box.height)
      };
    }
  } // namespace

  Overview::CardPose Overview::spreadCardPose(Card& card, const PreviewMetrics& metrics, const wlr_box& world) {
    const SpreadBox origin = spreadCardOrigin(card);
    const SpreadBox cell = spreadInterpolate(
        card.spread.landFrom.value_or(card.spread.cellFrom), card.spread.cell, m_spreadReflow.current()
    );
    SpreadBox at = card.spread.included ? spreadInterpolate(origin, spreadFit(origin, cell), m_progress) : origin;
    const bool dragged = &card == m_spreadDragCard && card.spread.included;
    if (dragged) {
      at.x += m_spreadDragX - m_pressX;
      at.y += m_spreadDragY - m_pressY;
    }
    const double z = at.width / origin.width;
    card.spread.scale = z;
    const FrameInsets insets = frameInsets(*card.view);
    CardPose pose;
    pose.box = {
        static_cast<int>(std::lround(at.x + insets.side * z)),
        static_cast<int>(std::lround(at.y + (insets.side + insets.top) * z)),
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
      pose.opacity = hiddenOrigin ? static_cast<float>(std::clamp(m_progress * 4.0, 0.0, 1.0)) : 1.0F;
      if (Output* destination = cardOutput(card); destination != card.owner->output) {
        wlr_box landing{};
        wlr_output_layout_get_box(m_server->outputLayout(), destination->wlr(), &landing);
        const int right = std::max(visible.x + visible.width, landing.x + landing.width);
        const int bottom = std::max(visible.y + visible.height, landing.y + landing.height);
        visible.x = std::min(visible.x, landing.x);
        visible.y = std::min(visible.y, landing.y);
        visible.width = right - visible.x;
        visible.height = bottom - visible.y;
      }
    } else {
      // Left out of the spread: fades in place. A transient pad card fades from its own opacity even though its pad's
      // workspace is never the active one, so the hidden-origin rule must not blank it outright.
      const float fade = static_cast<float>(std::clamp(1.0 - m_progress, 0.0, 1.0));
      pose.opacity = card.transient ? card.transient->fadeFrom * fade : (hiddenOrigin ? 0.0F : fade);
    }
    pose.clip = wlr_box{visible.x - pose.box.x, visible.y - pose.box.y, visible.width, visible.height};
    if (dragged) {
      // Held toward a strip tile, possibly on another output: unclipped, at the drag opacity.
      pose.opacity = static_cast<float>(config().appearance.dragOpacity);
      pose.clip = std::nullopt;
    }
    pose.shadowAlpha = pose.opacity;
    return pose;
  }

  SpreadBox Overview::spreadInsetBox(const OutputState& state, const PreviewMetrics& metrics, double progress) const {
    std::vector<SpreadBox> windowBounds;
    for (const Card* card : m_spreadOrder) {
      if (cardOutput(*card) == state.output) {
        windowBounds.push_back(spreadFit(
            spreadCardOrigin(*card),
            card->spread.landFrom
                ? card->spread.cell
                : spreadInterpolate(card->spread.cellFrom, card->spread.cell, m_spreadReflow.current())
        ));
      }
    }
    return spreadWallpaperBox(
        spreadBox(metrics.outputBox), spreadStripLayout(state, metrics).remaining, windowBounds, progress
    );
  }

  SpreadStrip Overview::spreadStripLayout(const OutputState& state, const PreviewMetrics& metrics) const {
    const WorkspaceGroup* group = state.output->workspaceGroup();
    if (state.strip == nullptr || group == nullptr || metrics.outputBox.height <= 0) {
      return {{}, spreadBox(metrics.usableBox)};
    }
    return spreadStrip(
        spreadBox(metrics.usableBox), static_cast<double>(metrics.outputBox.width) / metrics.outputBox.height,
        group->workspaceCount(), metrics.axis == WorkspaceAxis::Horizontal
    );
  }

  void Overview::layoutSpreadBackground(OutputState& state, const PreviewMetrics& metrics) const {
    const SpreadBox inset = spreadInsetBox(state, metrics, m_progress);
    const wlr_box full{
        static_cast<int>(std::lround(inset.x)), static_cast<int>(std::lround(inset.y)),
        static_cast<int>(std::lround(inset.width)), static_cast<int>(std::lround(inset.height))
    };
    // Cover the inset without stretching the wallpaper when panel reservations change its aspect ratio; the row clip
    // and corner box trim the excess.
    const double z = std::max(inset.width / metrics.outputBox.width, inset.height / metrics.outputBox.height);
    const int radius = workspaceBackgroundRadius();
    for (size_t index = 0; index < state.workspaceBackgrounds.size(); ++index) {
      const WorkspaceBackground& background = state.workspaceBackgrounds[index];
      if (index != state.activeWorkspaceIndex) {
        wlr_scene_node_set_enabled(&background.tree->node, false);
        continue;
      }
      if (background.shadow != nullptr) {
        // Laid out like a window's own shadow (SurfaceShadow::update), around the inset instead of a window.
        const auto& style = config().appearance.shadow;
        const auto& shadow = config().colors.shadow;
        const int sigma = style.softness;
        wlr_scene_node_set_position(
            &background.shadow->node, full.x - sigma + style.offsetX, full.y - sigma + style.offsetY
        );
        wlr_scene_shadow_set_size(background.shadow, full.width + sigma * 2, full.height + sigma * 2);
        wlr_scene_shadow_set_blur_sigma(background.shadow, static_cast<float>(sigma));
        wlr_scene_shadow_set_corner_radius(background.shadow, radius);
        const float color[4] = {
            shadow[0], shadow[1], shadow[2], shadow[3] * static_cast<float>(std::clamp(m_progress, 0.0, 1.0))
        };
        wlr_scene_shadow_set_color(background.shadow, color);
        wlr_scene_shadow_set_clipped_region(
            background.shadow,
            clipped_region{
                .area = {sigma - style.offsetX, sigma - style.offsetY, full.width, full.height},
                .corners = corner_radii_all(radius),
                .inside = false
            }
        );
      }
      layoutBackgroundRow(
          background, metrics, full, z, (full.width - metrics.outputBox.width * z) / 2,
          (full.height - metrics.outputBox.height * z) / 2, radius, true
      );
    }
  }

  SpreadBox Overview::spreadCardOrigin(const Card& card) const {
    wlr_box output{};
    wlr_output_layout_get_box(m_server->outputLayout(), card.owner->output->wlr(), &output);
    const WorkspaceGroup* group = card.owner->output->workspaceGroup();
    const double active = group != nullptr && group->active() != nullptr
        ? static_cast<double>(group->active()->index())
        : static_cast<double>(card.owner->activeWorkspaceIndex);
    // The spread places the whole decorated frame (borders and title bar), so decorations stay inside the grid cell
    // and the wallpaper inset instead of overhanging them. spreadCardPose maps the frame back to the content box.
    const FrameInsets insets = frameInsets(*card.view);
    const wlr_box& content = card.view->presentedBox();
    const SpreadBox frame{
        content.x - insets.side, content.y - insets.side - insets.top, content.width + 2 * insets.side,
        content.height + 2 * insets.side + insets.top
    };
    return spreadOrigin(
        frame, spreadBox(output), card.view->pinned() ? 0.0 : static_cast<double>(card.workspaceIndex) - active,
        group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal
    );
  }

  void Overview::refreshSpreadLayout() {
    m_spreadLayoutDirty = false;
    m_spreadOrder.clear();
    std::vector<SpreadBox> outputs;
    outputs.reserve(m_outputs.size());
    size_t invoking = m_outputs.size();
    for (const auto& state : m_outputs) {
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
        // A transient pad card takes no grid cell; it fades in place at its own position instead.
        card->spread.included = !card->transient
            && (settings.allWorkspaces || card->view->pinned() || card->workspaceIndex == state->activeWorkspaceIndex);
        if (!card->spread.included) {
          continue;
        }
        cards.push_back(card.get());
        origins.push_back(spreadCardOrigin(*card));
        owners.push_back(output);
      }
    }
    const SpreadLayout layout = spreadLayoutOnOutputs(outputs, origins, owners, invoking, settings.allOutputs);
    const bool landed = m_spreadReflow.current() >= 1.0;
    for (size_t index = 0; index < cards.size() && index < layout.cells.size(); ++index) {
      std::optional<SpreadBox>& landFrom = cards[index]->spread.landFrom;
      if (landFrom) {
        landFrom = landed
            ? std::nullopt
            : std::optional(spreadInterpolate(*landFrom, cards[index]->spread.cell, m_spreadReflow.current()));
      }
      cards[index]->spread.cellFrom = cards[index]->spread.cell.width > 0
          ? spreadInterpolate(cards[index]->spread.cellFrom, cards[index]->spread.cell, m_spreadReflow.current())
          : layout.cells[index];
      cards[index]->spread.cell = layout.cells[index];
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
      m_spreadSelected = m_spreadOrder.empty() ? nullptr : m_spreadOrder.front()->view;
    }
  }

  void Overview::selectSpreadCard(Card* card) {
    if (card == nullptr || card->view == m_spreadSelected) {
      return;
    }
    m_spreadSelected = card->view;
    // Selection is local to the overview. Do not activate a workspace or send client focus while browsing cards.
    clearShortcutInput();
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
    m_server->cursor()->overrideCursor(nullptr);
    // The drop target ring goes with the drag; the next pointer motion brings back a hover ring.
    m_stripHover = nullptr;
    if (card == nullptr) {
      return;
    }
    const SpreadBox current = spreadInterpolate(
        card->spread.landFrom.value_or(card->spread.cellFrom), card->spread.cell, m_spreadReflow.current()
    );
    const SpreadBox released{
        current.x + m_spreadDragX - m_pressX, current.y + m_spreadDragY - m_pressY, current.width, current.height
    };
    View* view = card->view;
    if (target != nullptr && view->mapped() && view->workspace() != nullptr && view->workspace() != target) {
      moveViewToWorkspace(*m_server, *view, *target, /*follow=*/false);
    }
    // A fresh layout restarts the reflow; the card then glides from where it was let go into its cell.
    refreshSpreadLayout();
    // The move can rebuild the card (a window pinned mid-drag is re-carded), so look it up again.
    if (Card* landed = findCard(view); landed != nullptr && landed->spread.included) {
      landed->spread.landFrom = released;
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
