#include "core/color.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "output/output.h"
#include "overview/app_icons.h"
#include "overview/overview.h"
#include "scene/chrome_frame.h"
#include "scene/text_buffer.h"
#include "scene/update_batch.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <format>
#include <linux/input-event-codes.h>
#include <ranges>
#include <tuple>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {
  namespace {
    constexpr uint32_t kHoldMask = WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO;
    constexpr int kSlots = 5;
    using Color = std::array<float, 4>;

    int pixels(double n) { return static_cast<int>(std::lround(n)); }

    void rect(wlr_scene_rect* node, const wlr_box& box, int radius, const Color& color) {
      if (node == nullptr) {
        return;
      }
      wlr_scene_node_set_position(&node->node, box.x, box.y);
      wlr_scene_rect_set_size(node, box.width, box.height);
      wlr_scene_rect_set_corner_radius(node, std::min({radius, box.width / 2, box.height / 2}));
      wlr_scene_rect_set_color(node, color.data());
    }

    void label(
        wlr_scene_tree* tree, wlr_scene_buffer*& node, std::string_view text, const Color& color, int width, int x,
        int y, double scale
    ) {
      if (text.empty() || width <= 0) {
        if (node != nullptr) {
          wlr_scene_node_set_enabled(&node->node, false);
        }
        return;
      }
      const auto rendered = renderTextBuffer(
          {.markup = std::format("<span foreground='{}'>{}</span>", rgbaHex(color), escapeMarkup(text)),
           .font = config().appearance.titleBar.font,
           .maxWidth = width,
           .padding = 0,
           .scale = scale,
           .ellipsize = true}
      );
      if (rendered.buffer == nullptr) {
        return;
      }
      if (node == nullptr) {
        node = wlr_scene_buffer_create(tree, rendered.buffer);
      } else {
        wlr_scene_buffer_set_buffer(node, rendered.buffer);
      }
      wlr_buffer_drop(rendered.buffer);
      if (node == nullptr) {
        return;
      }
      wlr_scene_node_set_enabled(&node->node, true);
      wlr_scene_buffer_set_dest_size(node, rendered.logicalWidth, rendered.logicalHeight);
      wlr_scene_node_set_position(&node->node, x - rendered.logicalWidth / 2, y - rendered.logicalHeight / 2);
    }

    // The final, possibly short, grid row is still a row when wrapping upward.
    constexpr size_t step(size_t index, size_t count, int direction, size_t columns) {
      if (columns >= count) {
        columns = 1;
      }
      const size_t rows = (count + columns - 1) / columns;
      const size_t next = (index / columns + (direction < 0 ? rows - 1 : 1)) % rows;
      return std::min(count - 1, next * columns + index % columns);
    }
    static_assert(step(4, 12, -1, 5) == 11 && step(11, 12, 1, 5) == 1 && step(0, 4, -1, 5) == 3);
  } // namespace

  Overview::SwitchTile::~SwitchTile() {
    card.surfaces.clear();
    if (card.tree != nullptr) {
      wlr_scene_node_destroy(&card.tree->node);
    }
  }

  Overview::Switcher::~Switcher() {
    tiles.clear();
    if (tree != nullptr) {
      wlr_scene_node_destroy(&tree->node);
    }
  }

  void Overview::cycleSwitcher(bool reverse, bool hold, uint32_t modifiers, std::string_view scope, bool openOnly) {
    if (m_server->sessionLocked()
        || m_server->seat()->wlr()->drag != nullptr
        || m_server->focus().exclusiveKeyboardLayer() != nullptr) {
      return;
    }
    if (m_active && !switching()) {
      forceClose();
    }
    const bool opening = !switching();
    if (opening) {
      auto* output = m_server->outputFromWlr(m_server->preferredOutput());
      if (output == nullptr || !output->wlr()->enabled) {
        return;
      }
      auto state = std::make_unique<Switcher>();
      state->output = output;
      state->original = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface);
      state->tree = wlr_scene_tree_create(m_server->sceneRoots().tree(SceneRoot::Overlays));
      if (state->tree == nullptr) {
        return;
      }
      const Color clear{};
      state->scrim = wlr_scene_rect_create(state->tree, 1, 1, clear.data());
      state->panel = wlr_scene_rect_create(state->tree, 1, 1, clear.data());
      m_server->cursor()->resetMode();
      m_switcher = std::move(state);
    }
    auto& s = *m_switcher;
    if (opening || !scope.empty()) {
      const auto& cfg = config().overview.switcher;
      s.allOutputs = scope.empty() ? cfg.showAllOutputs : scope == "all" || scope == "workspace";
      s.workspaceOnly = scope.empty() ? cfg.currentWorkspaceOnly : scope == "workspace" || scope == "current";
      refreshSwitcher();
      if (!switching()) {
        return;
      }
    }
    if (opening) {
      m_active = true;
      m_server->cursor()->resetWheelAccumulation();
      m_server->focus().clearKeyboardFocus();
      if (s.original != nullptr) {
        s.original->applySeatFocus(false, false);
      }
      m_server->cursor()->clearPointerFocus();
      m_server->cursor()->clearConstraint();
      m_server->cursor()->refreshInteractiveCursor();
      m_server->notifyOverviewChanged();
    }
    if (hold && s.held == 0) {
      s.held = modifiers & kHoldMask;
    }
    // A quick press and release needs selection and focus, but no mirrors, text or icon work.
    if (opening && hold) {
      s.pendingLayout = true;
      wlr_output_schedule_frame(s.output->wlr());
    }
    if (!openOnly && (!opening || (s.original != nullptr && s.windows.front() == s.original->placementRoot()))) {
      selectSwitcher(reverse ? -1 : 1);
    } else if (opening) {
      layoutSwitcher();
    }
    // IPC can arrive after the initiating shortcut was already released.
    if (hold && s.held == 0) {
      finishSwitcher(s.windows[s.selected]);
    }
  }

  void Overview::switcherModifiers(uint32_t modifiers) {
    if (switching() && (m_switcher->held & ~modifiers) != 0) {
      finishSwitcher(m_switcher->windows[m_switcher->selected]);
    }
  }

  void Overview::cancelSwitcher() {
    if (switching()) {
      finishSwitcher(nullptr);
    }
  }

  void Overview::finishSwitcher(View* target) {
    View* original = m_switcher->original;
    m_switcher.reset();
    if (!m_active) {
      return;
    }
    m_active = false;
    m_server->cursor()->resetWheelAccumulation();
    m_server->cursor()->refreshInteractiveCursor();
    m_server->scheduleSuspensionSync();
    m_server->notifyOverviewChanged();
    if (target != nullptr && target->mapped()) {
      m_server->focus().focusView(target, FocusReason::ForeignActivation);
      if (config().input.cursor.followsFocus) {
        m_server->cursor()->warpToView(*target);
      }
    } else if (original != nullptr && original->mapped() && original->onActiveWorkspace() && !original->minimized()) {
      m_server->focus().focusView(original, FocusReason::Refocus);
    } else {
      m_server->focus().refocus();
    }
  }

  void Overview::refreshSwitcher(View* removed) {
    auto& s = *m_switcher;
    View* selected = s.windows.empty() ? nullptr : s.windows[s.selected];
    if (s.original == removed) {
      s.original = nullptr;
    }
    if (s.pressed == removed) {
      s.pressed = nullptr;
    }
    s.windows.clear();
    // The registry already owns the compositor-wide MRU order, including inactive workspaces.
    for (const auto& entry : m_server->registry().placementRoots()) {
      View* view = entry.get();
      if (view == removed || !view->mapped() || !view->inputDelegate()->acceptsKeyboardFocus()) {
        continue;
      }
      Workspace* ws = view->workspace();
      if (ws == nullptr || (ws->scratchpad() && !view->onActiveWorkspace())) {
        continue;
      }
      if (!s.allOutputs && view->currentOutput() != s.output) {
        continue;
      }
      if (s.workspaceOnly && !view->onActiveWorkspace() && !view->pinned()) {
        continue;
      }
      s.windows.push_back(view);
    }
    if (s.windows.empty()) {
      cancelSwitcher();
      return;
    }
    if (!config().overview.switcher.mru) {
      std::ranges::stable_sort(s.windows, {}, [](const View* v) {
        return std::tuple{v->workspace()->index(), v->layoutY(), v->layoutX()};
      });
    }
    if (s.original != nullptr) {
      const auto it = std::ranges::find(s.windows, s.original->placementRoot());
      if (it != s.windows.end()) {
        std::rotate(s.windows.begin(), it, it + 1);
      }
    }
    const auto found = std::ranges::find(s.windows, selected);
    s.selected = found == s.windows.end() ? std::min(s.selected, s.windows.size() - 1)
                                          : static_cast<size_t>(found - s.windows.begin());
    if (m_active) {
      layoutSwitcher();
    }
  }

  void Overview::selectSwitcher(int direction, bool byRow) {
    auto& s = *m_switcher;
    const size_t columns = byRow && config().overview.switcher.style == SwitcherStyle::Grid ? kSlots : 1;
    s.selected = step(s.selected, s.windows.size(), direction, columns);
    layoutSwitcher();
  }

  bool Overview::switcherKey(uint32_t key) {
    auto& s = *m_switcher;
    switch (key) {
    case XKB_KEY_Escape:
      cancelSwitcher();
      break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
      finishSwitcher(s.windows[s.selected]);
      break;
    case XKB_KEY_ISO_Left_Tab:
    case XKB_KEY_Left:
      selectSwitcher(-1);
      break;
    case XKB_KEY_Tab:
    case XKB_KEY_Right:
      selectSwitcher(1);
      break;
    case XKB_KEY_Up:
      selectSwitcher(-1, true);
      break;
    case XKB_KEY_Down:
      selectSwitcher(1, true);
      break;
    case XKB_KEY_Delete:
      s.windows[s.selected]->requestClose();
      break;
    default:
      return false;
    }
    return true;
  }

  void Overview::layoutSwitcher() {
    if (m_switcher->pendingLayout) {
      return;
    }
    const SceneUpdateBatch batch(m_server->scene());
    auto& s = *m_switcher;
    const auto& cfg = config().overview.switcher;
    const auto& colors = config().colors;
    const bool carousel = cfg.style == SwitcherStyle::Carousel;
    const bool compact = cfg.style == SwitcherStyle::Compact;
    const bool icons = cfg.style == SwitcherStyle::Icons;
    const bool grid = cfg.style == SwitcherStyle::Grid;
    const int count = static_cast<int>(s.windows.size());
    const int selected = static_cast<int>(s.selected);
    assert(selected >= 0 && selected < count);
    wlr_box output{};
    wlr_output_layout_get_box(m_server->outputLayout(), s.output->wlr(), &output);
    PreviewProjection projection{.outputBox = output, .outputScale = s.output->wlr()->scale};
    wlr_output_transformed_resolution(s.output->wlr(), &projection.outputPixelWidth, &projection.outputPixelHeight);
    const auto aligned = [&](const wlr_box& box) {
      return alignPreviewBox(
          projection,
          {static_cast<double>(box.x), static_cast<double>(box.y), static_cast<double>(box.width),
           static_cast<double>(box.height)}
      );
    };
    wlr_scene_tree_set_clip(s.tree, &output);
    rect(s.scrim, output, 0, {0, 0, 0, 0.3F});
    wlr_box area = s.output->usableArea();
    if (area.width <= 0 || area.height <= 0) {
      area = output;
    }
    const int padding = carousel ? 0 : icons ? 12 : 16;
    const int gap = icons ? 8 : 12;
    const int header = cfg.showCount ? 32 + gap : 0;
    const int caption = cfg.showCaption ? (icons ? 32 + gap : grid ? 44 : 56) : 0;
    const int availableW = std::max(1, area.width - 64 - padding * 2);
    const int availableH = std::max(1, (grid ? pixels(area.height * 0.7) : area.height - 64) - padding * 2 - header);
    int cols = std::min(count, kSlots);
    int rows = 1;
    int width = 220, height = 141;
    double fit = 1;
    int stripW = 0, stripH = 0;
    if (carousel) {
      if (cols > 3 && availableW < 1580 * 0.72) {
        cols = 3;
      }
      const int desired = 500 + (cols >= 2 ? 640 : 0) + (cols >= 4 ? 440 : 0);
      fit = std::min({1.0, availableW / static_cast<double>(desired), std::max(1, availableH - caption) / 316.0});
      stripW = pixels(desired * fit);
      stripH = pixels(316 * fit) + caption;
    } else if (icons) {
      cols = std::min(count, std::max(1, (availableW + gap) / (72 + gap)));
      rows = (count + cols - 1) / cols;
      width = height = std::max(1, std::min({72, availableW, (availableH - caption + gap) / rows - gap}));
      stripW = (width + gap) * cols - gap;
      stripH = (height + gap) * rows - gap + caption;
    } else {
      width = std::max(1, std::min({220, (availableW + gap) / cols - gap, pixels((availableH - caption - 3) * 1.6)}));
      height = pixels(width / 1.6) + 3 + caption;
      stripW = (width + gap) * cols - gap;
      if (grid) {
        const int totalRows = (count + cols - 1) / cols;
        rows = std::clamp((availableH + gap) / (height + gap), 1, totalRows);
        const int row = selected / cols;
        s.firstRow = static_cast<size_t>(
            std::clamp(static_cast<int>(s.firstRow), std::max(0, row - rows + 1), std::min(row, totalRows - rows))
        );
      }
      stripH = (height + gap) * rows - gap;
    }
    const int left = area.x + (area.width - stripW) / 2;
    const int top = area.y + (area.height - stripH + header) / 2;
    s.panelBox = {left - padding, top - header - padding, stripW + padding * 2, stripH + header + padding * 2};
    if (compact || icons) {
      rect(s.panel, s.panelBox, 18, colors.background);
    } else if (cfg.showCount) {
      rect(s.panel, {left + stripW / 2 - 44, top - header, 88, 32}, 16, colors.background);
    }
    if (cfg.showCount) {
      label(
          s.tree, s.count, std::format("{} / {}", selected + 1, count), colors.textPrimary, 86, left + stripW / 2,
          top - header + 16, s.output->wlr()->scale
      );
    }

    const int first = grid ? static_cast<int>(s.firstRow) * cols : 0;
    const int visible = std::min(rows * cols, count - first);
    const bool opening = s.tiles.empty();
    s.motionPixels = 0;
    std::vector<std::unique_ptr<SwitchTile>> next;
    next.reserve(static_cast<size_t>(visible));
    for (int slot = 0; slot < visible; ++slot) {
      const int offset = slot - cols / 2;
      const int index = carousel || compact ? (selected + count + offset) % count : first + slot;
      View* view = s.windows[static_cast<size_t>(index)];
      auto old = std::ranges::find_if(s.tiles, [view](const auto& tile) { return tile && tile->card.view == view; });
      const bool entering = old == s.tiles.end();
      auto tile = entering ? std::make_unique<SwitchTile>() : std::move(*old);
      auto& card = tile->card;
      if (entering) {
        card.overview = this;
        card.view = view;
        card.tree = wlr_scene_tree_create(s.tree);
        if (card.tree == nullptr) {
          continue;
        }
        (void)umbrielfx_scene_node_share_capture_policy(&card.tree->node, &view->sceneTree()->node);
        tile->frame = wlr_scene_rect_create(card.tree, 1, 1, colors.background.data());
        tile->fill = wlr_scene_rect_create(card.tree, 1, 1, colors.background.data());
        if (!icons) {
          card.surfaceTree = wlr_scene_tree_create(card.tree);
          if (card.surfaceTree == nullptr) {
            continue;
          }
          forEachCardSurface(&card, addCardSurface);
        }
      } else if (!icons) {
        syncCardSurfaces(&card);
      }
      tile->depth = index == selected ? 0 : carousel ? std::abs(offset) : 1;
      const bool captioned = cfg.showCaption && ((!carousel && !icons) || index == selected);
      if (carousel) {
        const int distance = std::abs(offset);
        const int w = std::max(1, pixels((distance == 0 ? 500 : distance == 1 ? 380 : 280) * fit));
        const int h = std::max(1, pixels(w / 1.6) + 3);
        const int center = left
            + stripW / 2
            + (offset < 0 ? -1 : 1)
                * pixels(
                    (distance == 0       ? 0
                         : distance == 1 ? 380
                                         : 650)
                    * fit
                );
        tile->target = {center - w / 2, top + (stripH - caption - h) / 2, w, h + (captioned ? caption : 0)};
      } else {
        const int row = slot / cols;
        const int shift = grid ? (cols - std::min(cols, count - first - row * cols)) * (width + gap) / 2 : 0;
        tile->target = {left + shift + (slot % cols) * (width + gap), top + row * (height + gap), width, height};
      }
      const auto& box = tile->target;
      tile->to = aligned(box);
      // Retarget from the last presentation without snapping an in-flight tile again.
      tile->from = tile->current;
      if (entering) {
        const int inset = box.width / (opening ? 40 : 20);
        tile->from = aligned(
            {box.x + inset + (opening ? 0 : (offset < 0 ? -1 : 1) * box.width / 4), box.y + inset,
             std::max(1, box.width - 2 * inset), std::max(1, box.height - 2 * inset)}
        );
      }
      rect(
          tile->frame, {0, 0, box.width, box.height}, 14,
          index == selected ? colors.accentPrimary : colors.border.unfocused
      );
      const wlr_box fill{3, 3, std::max(1, box.width - 6), std::max(1, box.height - 6)};
      rect(tile->fill, fill, 11, colors.background);
      if (tile->fill != nullptr) {
        presentSwitchChild(*tile, &tile->fill->node, fill);
      }
      if (index == selected) {
        tile->shadow.update(card.tree, box.width, box.height, 0, 14);
      } else {
        tile->shadow.hide();
      }
      card.box = {
          5, 5, std::max(1, box.width - 10), std::max(1, box.height - 10 - (captioned && !icons ? caption : 0))
      };
      tile->closeBox = {carousel && offset < 0 ? 8 : box.width - 32, 8, 24, 24};
      if (!icons) {
        layoutSwitchPreview(*tile);
      }
      updateSwitchTile(*tile);
      next.push_back(std::move(tile));
    }
    s.tiles = std::move(next);
    if (carousel) {
      std::ranges::sort(s.tiles, std::greater{}, [](const auto& tile) { return tile->depth; });
    }
    for (auto& tile : s.tiles) {
      s.motionPixels = std::max(s.motionPixels, previewEdgeTravel(tile->from, tile->to, projection.outputScale));
      wlr_scene_node_raise_to_top(&tile->card.tree->node);
    }
    hoverSwitcher(nullptr);
    const auto& animation = config().animation;
    const bool animate = animation.enabled && animation.overview.enabled && (opening || carousel || compact || grid);
    if (animate && s.motionPixels > 0) {
      s.motion.snap(0);
      s.motion.retarget(1, animation.overview.durationMs, animation.overview.curve);
      s.motion.seedStartMsec(static_cast<double>(m_server->animationClockMsec()));
    } else {
      s.motion.snap(1);
    }
    presentSwitcher();
    m_server->scheduleSuspensionSync();
    wlr_output_schedule_frame(s.output->wlr());
  }

  void Overview::presentSwitchChild(const SwitchTile& tile, wlr_scene_node* node, const wlr_box& box) {
    const double scale = m_switcher->output->wlr()->scale;
    const wlr_fbox child = alignPreviewChild(tile.target, tile.to, scale, box);
    presentPreviewNode(node, box, child);
    // Interior edges are bounded by the tile. Icon captions can extend across the whole panel.
    if (child.x < 0
        || child.y < 0
        || child.x + child.width > tile.target.width
        || child.y + child.height > tile.target.height) {
      const auto project = [&](const wlr_fbox& parent) {
        const double sx = parent.width / tile.target.width;
        const double sy = parent.height / tile.target.height;
        return wlr_fbox{parent.x + child.x * sx, parent.y + child.y * sy, child.width * sx, child.height * sy};
      };
      m_switcher->motionPixels =
          std::max(m_switcher->motionPixels, previewEdgeTravel(project(tile.from), project(tile.to), scale));
    }
  }

  void Overview::presentSwitchLabel(const SwitchTile& tile, wlr_scene_buffer* label) {
    if (label != nullptr && label->node.enabled && label->dst_width > 0 && label->dst_height > 0) {
      presentSwitchChild(tile, &label->node, {label->node.x, label->node.y, label->dst_width, label->dst_height});
    }
  }

  void Overview::layoutSwitchPreview(SwitchTile& tile) {
    Card& card = tile.card;
    const auto geometry = card.view->committedContentBox();
    const bool visible = geometry.width > 0 && geometry.height > 0;
    wlr_scene_node_set_enabled(&card.surfaceTree->node, visible);
    if (!visible) {
      return;
    }
    const auto inner = card.box;
    const double fit = std::min(
        static_cast<double>(inner.width) / geometry.width, static_cast<double>(inner.height) / geometry.height
    );
    const int width = std::max(1, pixels(geometry.width * fit));
    const int height = std::max(1, pixels(geometry.height * fit));
    const wlr_box clip{0, 0, width, height};
    wlr_scene_tree_set_clip(card.surfaceTree, &clip);
    const wlr_box preview{inner.x + (inner.width - width) / 2, inner.y + (inner.height - height) / 2, width, height};
    wlr_scene_node_set_position(&card.surfaceTree->node, preview.x, preview.y);
    presentSwitchChild(tile, &card.surfaceTree->node, preview);
    PreviewMetrics metrics{};
    Output* output = m_switcher->output;
    wlr_output_layout_get_box(m_server->outputLayout(), output->wlr(), &metrics.outputBox);
    metrics.outputScale = output->wlr()->scale;
    wlr_output_transformed_resolution(output->wlr(), &metrics.outputPixelWidth, &metrics.outputPixelHeight);
    card.box = clip;
    layoutCardSurfaces(card, metrics, geometry, {}, 8, 8, 0, 1.0F);
    card.box = inner;
  }

  void Overview::refreshSwitcherIcons() {
    if (!switching()) {
      return;
    }
    const SceneUpdateBatch batch(m_server->scene());
    for (const auto& tile : m_switcher->tiles) {
      updateSwitchTile(*tile);
    }
  }

  void Overview::updateSwitchTile(SwitchTile& tile) {
    auto& s = *m_switcher;
    auto& card = tile.card;
    View& view = *card.view;
    const auto& cfg = config().overview.switcher;
    const auto& colors = config().colors;
    const bool icons = cfg.style == SwitcherStyle::Icons;
    const bool selected = s.windows[s.selected] == &view;
    const auto& box = tile.target;
    const double scale = std::max(1.0, std::ceil(static_cast<double>(s.output->wlr()->scale)));
    if (icons || cfg.showAppIcon) {
      if (!m_appIcons) {
        m_appIcons = std::make_unique<AppIcons>(*this, wl_display_get_event_loop(m_server->display()));
      }
      const int size = icons ? std::max(1, pixels(box.width * 0.75)) : std::clamp(pixels(box.width * 0.12), 20, 60);
      const int x = icons ? (box.width - size) / 2 : tile.closeBox.x == 8 && !selected ? 10 : box.width - size - 10;
      const int y = icons ? (box.height - size) / 2 : card.box.height - size - 5;
      auto* image = m_appIcons->get(view, pixels(size * scale), cfg.colorizeIcons);
      if (image != nullptr) {
        if (tile.icon == nullptr) {
          tile.icon = wlr_scene_buffer_create(card.tree, image);
        } else if (tile.icon->buffer != image) {
          wlr_scene_buffer_set_buffer(tile.icon, image);
        }
        if (tile.icon != nullptr) {
          wlr_scene_buffer_set_dest_size(tile.icon, size, size);
          wlr_scene_node_set_position(&tile.icon->node, x, y);
          presentSwitchChild(tile, &tile.icon->node, {x, y, size, size});
        }
      } else if (tile.fallback == nullptr) {
        label(card.tree, tile.fallback, "▣", colors.textPrimary, size, x + size / 2, y + size / 2, scale);
      }
      if (tile.icon != nullptr) {
        wlr_scene_node_set_enabled(&tile.icon->node, image != nullptr);
      }
      if (tile.fallback != nullptr) {
        wlr_scene_node_set_enabled(&tile.fallback->node, image == nullptr);
        presentSwitchLabel(tile, tile.fallback);
      }
    }
    if (view.minimized()) {
      if (tile.minimized == nullptr) {
        tile.minimized = wlr_scene_rect_create(card.tree, 1, 1, colors.accentPrimary.data());
      }
      const wlr_box mark{box.width / 2 - 8, card.box.height - 3, 16, 3};
      rect(tile.minimized, mark, 1, colors.accentPrimary);
      if (tile.minimized != nullptr) {
        presentSwitchChild(tile, &tile.minimized->node, mark);
      }
    }
    if (tile.minimized != nullptr) {
      wlr_scene_node_set_enabled(&tile.minimized->node, view.minimized());
    }
    const bool captioned = cfg.showCaption && (selected || (!icons && cfg.style != SwitcherStyle::Carousel));
    if (!captioned) {
      if (tile.title != nullptr) {
        wlr_scene_node_set_enabled(&tile.title->node, false);
      }
      if (tile.subtitle != nullptr) {
        wlr_scene_node_set_enabled(&tile.subtitle->node, false);
      }
      tile.captionWidth = 0;
      return;
    }
    const std::string_view app = view.appId() != nullptr ? view.appId() : "";
    const std::string_view title = view.title() != nullptr && *view.title() != 0 ? view.title() : app;
    const int width = (icons ? s.panelBox.width : box.width) - 20;
    const int x = icons ? s.panelBox.x + s.panelBox.width / 2 - box.x : box.width / 2;
    const auto subtitle = title == app ? std::string_view{} : app;
    const int y = icons ? s.panelBox.y + s.panelBox.height - 28 - box.y : box.height - (subtitle.empty() ? 23 : 32);
    const bool changed = tile.captionWidth != width || tile.subtitleText != subtitle;
    if (changed || tile.titleText != title) {
      tile.titleText = title;
      label(card.tree, tile.title, title, colors.textPrimary, width, x, y, scale);
    }
    if (changed) {
      tile.subtitleText = subtitle;
      if (!icons) {
        label(card.tree, tile.subtitle, subtitle, colors.textMuted, width, x, y + 19, scale);
      }
    }
    tile.captionWidth = width;
    presentSwitchLabel(tile, tile.title);
    presentSwitchLabel(tile, tile.subtitle);
  }

  Overview::SwitchTile* Overview::switchTileAt(double lx, double ly) const {
    for (const auto& tile : std::views::reverse(m_switcher->tiles)) {
      const auto& box = tile->current;
      if (lx >= box.x && lx < box.x + box.width && ly >= box.y && ly < box.y + box.height) {
        return tile.get();
      }
    }
    return nullptr;
  }

  void Overview::hoverSwitcher(SwitchTile* tile) {
    auto& s = *m_switcher;
    View* hovered = tile != nullptr ? tile->card.view : nullptr;
    if (s.hover == hovered) {
      return;
    }
    s.hover = hovered;
    const auto& colors = config().colors;
    for (const auto& entry : s.tiles) {
      const bool over = entry.get() == tile;
      if (entry->frame != nullptr) {
        const auto& color = entry->depth == 0 ? colors.accentPrimary
            : over                            ? colors.textMuted
                                              : colors.border.unfocused;
        wlr_scene_rect_set_color(entry->frame, color.data());
      }
      if (over && entry->close == nullptr && entry->card.surfaceTree != nullptr) {
        const auto& box = entry->closeBox;
        label(
            entry->card.tree, entry->close, "×", colors.textPrimary, box.width, box.x + box.width / 2,
            box.y + box.height / 2, s.output->wlr()->scale
        );
      }
      if (entry->close != nullptr) {
        wlr_scene_node_set_enabled(&entry->close->node, over);
        presentSwitchLabel(*entry, entry->close);
      }
    }
    m_server->cursor()->refreshInteractiveCursor();
  }

  void Overview::switcherButton(uint32_t button, bool pressed, double lx, double ly) {
    auto& s = *m_switcher;
    auto* tile = switchTileAt(lx, ly);
    if (tile == nullptr) {
      s.pressed = nullptr;
      if (pressed && !wlr_box_contains_point(&s.panelBox, lx, ly)) {
        cancelSwitcher();
      }
      return;
    }
    if (button != BTN_LEFT && button != BTN_MIDDLE) {
      return;
    }
    const auto& box = tile->current;
    const bool close = button == BTN_MIDDLE
        || (tile->card.surfaceTree != nullptr
            && wlr_box_contains_point(
                &tile->closeBox, (lx - box.x) * tile->target.width / box.width,
                (ly - box.y) * tile->target.height / box.height
            ));
    if (pressed) {
      s.pressed = tile->card.view;
      s.closePressed = close;
      return;
    }
    if (std::exchange(s.pressed, nullptr) != tile->card.view || s.closePressed != close) {
      return;
    }
    if (close) {
      tile->card.view->requestClose();
    } else {
      finishSwitcher(tile->card.view);
    }
  }

  void Overview::presentSwitcher() {
    const SceneUpdateBatch batch(m_server->scene());
    const double t = m_switcher->motion.current();
    for (const auto& tile : m_switcher->tiles) {
      tile->current = interpolatePreviewBox(tile->from, tile->to, t);
      const wlr_box box{pixels(tile->current.x), pixels(tile->current.y), tile->target.width, tile->target.height};
      auto* node = &tile->card.tree->node;
      wlr_scene_node_set_position(node, box.x, box.y);
      presentPreviewNode(node, box, tile->current);
    }
  }
} // namespace umbriel
