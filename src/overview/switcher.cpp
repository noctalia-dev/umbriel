#include "overview/switcher.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/color.h"
#include "core/seat_focus.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/app_icons.h"
#include "overview/hooks.h"
#include "overview/preview_geometry.h"
#include "overview/preview_nodes.h"
#include "overview/window_mirror.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "scene/text_buffer.h"
#include "scene/update_batch.h"
#include "view/registry.h"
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

    // A line of text centred on a point, cut to `width`.
    struct Caption {
      std::string_view text;
      const Color& color;
      int width = 0;
      int x = 0;
      int y = 0;
      double scale = 1.0;
    };

    void label(wlr_scene_tree* tree, wlr_scene_buffer*& node, const Caption& caption) {
      const auto& [text, color, width, x, y, scale] = caption;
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

  WindowSwitcher::WindowSwitcher(
      const SessionContext& session, const PreviewContext& context, const ViewRegistry& views, FocusManager& focus,
      const OverviewHooks& hooks, std::function<bool()> takeInput
  )
      : m_session(session), m_context(context), m_views(views), m_focus(focus), m_hooks(hooks),
        m_takeInput(std::move(takeInput)) {
    m_context.scene.clock.add(this);
  }

  WindowSwitcher::~WindowSwitcher() { m_context.scene.clock.remove(this); }

  WindowSwitcher::Tile::~Tile() {
    mirror.reset();
    if (tree != nullptr) {
      wlr_scene_node_destroy(&tree->node);
    }
  }

  WindowSwitcher::State::~State() {
    tiles.clear();
    if (tree != nullptr) {
      wlr_scene_node_destroy(&tree->node);
    }
  }

  void WindowSwitcher::cycle(bool reverse, bool hold, uint32_t modifiers, std::string_view scope, bool openOnly) {
    if (!m_takeInput()) {
      return;
    }
    const bool opening = !isOpen();
    if (opening) {
      auto* output = m_context.scene.outputs.preferred();
      if (output == nullptr || !output->wlr()->enabled) {
        return;
      }
      auto state = std::make_unique<State>();
      state->output = output;
      state->original = View::fromSurface(m_session.seat.surface());
      state->tree = wlr_scene_tree_create(m_context.scene.roots.tree(SceneRoot::Overlays));
      if (state->tree == nullptr) {
        return;
      }
      const Color clear{};
      state->scrim = wlr_scene_rect_create(state->tree, 1, 1, clear.data());
      state->panel = wlr_scene_rect_create(state->tree, 1, 1, clear.data());
      m_hooks.pointer.endGrab();
      m_state = std::move(state);
    }
    auto& s = *m_state;
    if (opening || !scope.empty()) {
      const auto& cfg = config().overview.switcher;
      s.allOutputs = scope.empty() ? cfg.showAllOutputs : scope == "all" || scope == "workspace";
      s.workspaceOnly = scope.empty() ? cfg.currentWorkspaceOnly : scope == "workspace" || scope == "current";
      refresh();
      if (!isOpen()) {
        return;
      }
    }
    if (opening) {
      m_state->shown = true;
      m_hooks.pointer.dropWheelTravel();
      m_focus.clearKeyboardFocus();
      if (s.original != nullptr) {
        s.original->activation().focus(false, false);
      }
      m_hooks.pointer.releaseWindows();
      m_hooks.pointer.cursorChanged();
      m_session.events.changed(StateEvent::Overview);
    }
    if (hold && s.held == 0) {
      s.held = modifiers & kHoldMask;
    }
    // A quick press and release needs selection and focus, but no mirrors, text or icon work.
    if (opening && hold) {
      s.pendingLayout = true;
      wlr_output_schedule_frame(s.output->wlr());
    }
    if (!openOnly && (!opening || (s.original != nullptr && s.windows.front() == s.original->attachment().root()))) {
      select(reverse ? -1 : 1);
    } else if (opening) {
      layout();
    }
    // IPC can arrive after the initiating shortcut was already released.
    if (hold && s.held == 0) {
      finish(s.windows[s.selected]);
    }
  }

  void WindowSwitcher::modifiersChanged(uint32_t modifiers) {
    if (isOpen() && (m_state->held & ~modifiers) != 0) {
      finish(m_state->windows[m_state->selected]);
    }
  }

  void WindowSwitcher::cancel() {
    if (isOpen()) {
      finish(nullptr);
    }
  }

  void WindowSwitcher::finish(View* target) {
    View* original = m_state->original;
    const bool shown = m_state->shown;
    m_state.reset();
    if (!shown) {
      return;
    }
    m_hooks.pointer.dropWheelTravel();
    m_hooks.pointer.cursorChanged();
    m_hooks.drawnWindowsChanged();
    m_session.events.changed(StateEvent::Overview);
    if (target != nullptr && target->mapped()) {
      m_focus.focusView(target, FocusReason::ForeignActivation);
      if (config().input.cursor.followsFocus) {
        m_hooks.pointer.warpTo(*target);
      }
    } else if (
        original != nullptr && original->mapped() && original->onActiveWorkspace() && !original->minimize().minimized()
    ) {
      m_focus.focusView(original, FocusReason::Refocus);
    } else {
      m_focus.refocus();
    }
  }

  void WindowSwitcher::refresh(const View* removed) {
    auto& s = *m_state;
    View* selected = s.windows.empty() ? nullptr : s.windows[s.selected];
    if (s.original == removed) {
      s.original = nullptr;
    }
    if (s.pressed == removed) {
      s.pressed = nullptr;
    }
    s.windows.clear();
    // The registry already owns the compositor-wide MRU order, including inactive workspaces.
    for (const auto& entry : m_views.placementRoots()) {
      View* view = entry.get();
      if (view == removed || !view->mapped() || !view->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
        continue;
      }
      Workspace* ws = view->workspace();
      if (ws == nullptr || (ws->scratchpad() && !view->onActiveWorkspace())) {
        continue;
      }
      if (!s.allOutputs && view->currentOutput() != s.output) {
        continue;
      }
      if (s.workspaceOnly && !view->onActiveWorkspace() && !view->placement().pinned()) {
        continue;
      }
      s.windows.push_back(view);
    }
    if (s.windows.empty()) {
      cancel();
      return;
    }
    if (!config().overview.switcher.mru) {
      std::ranges::stable_sort(s.windows, {}, [](const View* v) {
        return std::tuple{v->workspace()->index(), v->motion().layoutY(), v->motion().layoutX()};
      });
    }
    if (s.original != nullptr) {
      const auto it = std::ranges::find(s.windows, s.original->attachment().root());
      if (it != s.windows.end()) {
        std::rotate(s.windows.begin(), it, it + 1);
      }
    }
    const auto found = std::ranges::find(s.windows, selected);
    s.selected = found == s.windows.end() ? std::min(s.selected, s.windows.size() - 1)
                                          : static_cast<size_t>(found - s.windows.begin());
    if (s.shown) {
      layout();
    }
  }

  void WindowSwitcher::select(int direction, bool byRow) {
    auto& s = *m_state;
    const size_t columns = byRow && config().overview.switcher.style == SwitcherStyle::Grid ? kSlots : 1;
    s.selected = step(s.selected, s.windows.size(), direction, columns);
    layout();
  }

  bool WindowSwitcher::handleKey(uint32_t key) {
    auto& s = *m_state;
    switch (key) {
    case XKB_KEY_Escape:
      cancel();
      break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
      finish(s.windows[s.selected]);
      break;
    case XKB_KEY_ISO_Left_Tab:
    case XKB_KEY_Left:
      select(-1);
      break;
    case XKB_KEY_Tab:
    case XKB_KEY_Right:
      select(1);
      break;
    case XKB_KEY_Up:
      select(-1, true);
      break;
    case XKB_KEY_Down:
      select(1, true);
      break;
    case XKB_KEY_Delete:
      s.windows[s.selected]->role().close();
      break;
    default:
      return false;
    }
    return true;
  }

  void WindowSwitcher::layout() {
    if (m_state->pendingLayout) {
      return;
    }
    const SceneUpdateBatch batch(m_state->tree->node);
    auto& s = *m_state;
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
    wlr_output_layout_get_box(m_context.scene.outputs.layout(), s.output->wlr(), &output);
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
          s.tree, s.count,
          {.text = std::format("{} / {}", selected + 1, count),
           .color = colors.textPrimary,
           .width = 86,
           .x = left + stripW / 2,
           .y = top - header + 16,
           .scale = s.output->wlr()->scale}
      );
    }

    const int first = grid ? static_cast<int>(s.firstRow) * cols : 0;
    const int visible = std::min(rows * cols, count - first);
    const bool opening = s.tiles.empty();
    s.motionPixels = 0;
    std::vector<std::unique_ptr<Tile>> next;
    next.reserve(static_cast<size_t>(visible));
    for (int slot = 0; slot < visible; ++slot) {
      const int offset = slot - cols / 2;
      const int index = carousel || compact ? (selected + count + offset) % count : first + slot;
      View* view = s.windows[static_cast<size_t>(index)];
      auto old = std::ranges::find_if(s.tiles, [view](const auto& tile) { return tile && tile->view == view; });
      const bool entering = old == s.tiles.end();
      auto tile = entering ? std::make_unique<Tile>() : std::move(*old);
      if (entering) {
        tile->view = view;
        tile->tree = wlr_scene_tree_create(s.tree);
        if (tile->tree == nullptr) {
          continue;
        }
        (void)umbrielfx_scene_node_share_capture_policy(&tile->tree->node, &view->sceneTree()->node);
        tile->frame = wlr_scene_rect_create(tile->tree, 1, 1, colors.background.data());
        tile->fill = wlr_scene_rect_create(tile->tree, 1, 1, colors.background.data());
        if (!icons) {
          tile->surfaceTree = wlr_scene_tree_create(tile->tree);
          if (tile->surfaceTree == nullptr) {
            continue;
          }
          tile->mirror = std::make_unique<WindowMirror>(
              m_context.surfaces.colors, *view, tile->surfaceTree, nullptr, [this, raw = tile.get()] {
                const SceneUpdateBatch batch(m_state->tree->node);
                raw->mirror->sync();
                layoutPreview(*raw);
              }
          );
        }
      } else if (!icons) {
        tile->mirror->sync();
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
        presentChild(*tile, &tile->fill->node, fill);
      }
      if (index == selected) {
        tile->shadow.update(tile->tree, box.width, box.height, 0, 14);
      } else {
        tile->shadow.hide();
      }
      tile->box = {
          5, 5, std::max(1, box.width - 10), std::max(1, box.height - 10 - (captioned && !icons ? caption : 0))
      };
      tile->closeBox = {carousel && offset < 0 ? 8 : box.width - 32, 8, 24, 24};
      if (!icons) {
        layoutPreview(*tile);
      }
      updateTile(*tile);
      next.push_back(std::move(tile));
    }
    s.tiles = std::move(next);
    if (carousel) {
      std::ranges::sort(s.tiles, std::greater{}, [](const auto& tile) { return tile->depth; });
    }
    for (auto& tile : s.tiles) {
      s.motionPixels = std::max(s.motionPixels, previewEdgeTravel(tile->from, tile->to, projection.outputScale));
      wlr_scene_node_raise_to_top(&tile->tree->node);
    }
    hover(nullptr);
    const auto& animation = config().animation;
    const bool animate = animation.enabled && animation.overview.enabled && (opening || carousel || compact || grid);
    if (animate && s.motionPixels > 0) {
      s.motion.snap(0);
      s.motion.retarget(1, animation.overview.durationMs, animation.overview.curve);
      s.motion.seedStartMsec(static_cast<double>(m_context.scene.clock.nowMsec()));
    } else {
      s.motion.snap(1);
    }
    present();
    m_hooks.drawnWindowsChanged();
    wlr_output_schedule_frame(s.output->wlr());
  }

  void WindowSwitcher::presentChild(const Tile& tile, wlr_scene_node* node, const wlr_box& box) {
    const double scale = m_state->output->wlr()->scale;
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
      m_state->motionPixels =
          std::max(m_state->motionPixels, previewEdgeTravel(project(tile.from), project(tile.to), scale));
    }
  }

  void WindowSwitcher::presentLabel(const Tile& tile, wlr_scene_buffer* label) {
    if (label != nullptr && label->node.enabled && label->dst_width > 0 && label->dst_height > 0) {
      presentChild(tile, &label->node, {label->node.x, label->node.y, label->dst_width, label->dst_height});
    }
  }

  void WindowSwitcher::layoutPreview(Tile& tile) {
    const auto geometry = tile.view->presentation().contentBox();
    const bool visible = geometry.width > 0 && geometry.height > 0;
    wlr_scene_node_set_enabled(&tile.surfaceTree->node, visible);
    if (!visible) {
      return;
    }
    const auto inner = tile.box;
    const double fit = std::min(
        static_cast<double>(inner.width) / geometry.width, static_cast<double>(inner.height) / geometry.height
    );
    const int width = std::max(1, pixels(geometry.width * fit));
    const int height = std::max(1, pixels(geometry.height * fit));
    const wlr_box clip{0, 0, width, height};
    wlr_scene_tree_set_clip(tile.surfaceTree, &clip);
    const wlr_box preview{inner.x + (inner.width - width) / 2, inner.y + (inner.height - height) / 2, width, height};
    wlr_scene_node_set_position(&tile.surfaceTree->node, preview.x, preview.y);
    presentChild(tile, &tile.surfaceTree->node, preview);
    PreviewProjection projection{};
    wlr_output_layout_get_box(m_context.scene.outputs.layout(), m_state->output->wlr(), &projection.outputBox);
    projection.outputScale = m_state->output->wlr()->scale;
    wlr_output_transformed_resolution(
        m_state->output->wlr(), &projection.outputPixelWidth, &projection.outputPixelHeight
    );
    tile.mirror->layout(projection, {.geometry = geometry, .width = width, .height = height, .cornerRadius = 8});
  }

  void WindowSwitcher::updateTile(Tile& tile) {
    auto& s = *m_state;
    View& view = *tile.view;
    const auto& cfg = config().overview.switcher;
    const auto& colors = config().colors;
    const bool icons = cfg.style == SwitcherStyle::Icons;
    const bool selected = s.windows[s.selected] == &view;
    const auto& box = tile.target;
    const double scale = std::max(1.0, std::ceil(static_cast<double>(s.output->wlr()->scale)));
    if (icons || cfg.showAppIcon) {
      const int size = icons ? std::max(1, pixels(box.width * 0.75)) : std::clamp(pixels(box.width * 0.12), 20, 60);
      const int x = icons ? (box.width - size) / 2 : tile.closeBox.x == 8 && !selected ? 10 : box.width - size - 10;
      const int y = icons ? (box.height - size) / 2 : tile.box.height - size - 5;
      auto* image = m_context.icons.get(view, pixels(size * scale), cfg.colorizeIcons);
      if (image != nullptr) {
        if (tile.icon == nullptr) {
          tile.icon = wlr_scene_buffer_create(tile.tree, image);
        } else if (tile.icon->buffer != image) {
          wlr_scene_buffer_set_buffer(tile.icon, image);
        }
        if (tile.icon != nullptr) {
          wlr_scene_buffer_set_dest_size(tile.icon, size, size);
          wlr_scene_node_set_position(&tile.icon->node, x, y);
          presentChild(tile, &tile.icon->node, {x, y, size, size});
        }
      } else if (tile.fallback == nullptr) {
        label(tile.tree, tile.fallback, {"▣", colors.textPrimary, size, x + size / 2, y + size / 2, scale});
      }
      if (tile.icon != nullptr) {
        wlr_scene_node_set_enabled(&tile.icon->node, image != nullptr);
      }
      if (tile.fallback != nullptr) {
        wlr_scene_node_set_enabled(&tile.fallback->node, image == nullptr);
        presentLabel(tile, tile.fallback);
      }
    }
    if (view.minimize().minimized()) {
      if (tile.minimized == nullptr) {
        tile.minimized = wlr_scene_rect_create(tile.tree, 1, 1, colors.accentPrimary.data());
      }
      const wlr_box mark{box.width / 2 - 8, tile.box.height - 3, 16, 3};
      rect(tile.minimized, mark, 1, colors.accentPrimary);
      if (tile.minimized != nullptr) {
        presentChild(tile, &tile.minimized->node, mark);
      }
    }
    if (tile.minimized != nullptr) {
      wlr_scene_node_set_enabled(&tile.minimized->node, view.minimize().minimized());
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
    const std::string_view app = view.role().appId() != nullptr ? view.role().appId() : "";
    const std::string_view title =
        view.role().title() != nullptr && *view.role().title() != 0 ? view.role().title() : app;
    const int width = (icons ? s.panelBox.width : box.width) - 20;
    const int x = icons ? s.panelBox.x + s.panelBox.width / 2 - box.x : box.width / 2;
    const auto subtitle = title == app ? std::string_view{} : app;
    const int y = icons ? s.panelBox.y + s.panelBox.height - 28 - box.y : box.height - (subtitle.empty() ? 23 : 32);
    const bool changed = tile.captionWidth != width || tile.subtitleText != subtitle;
    if (changed || tile.titleText != title) {
      tile.titleText = title;
      label(tile.tree, tile.title, {title, colors.textPrimary, width, x, y, scale});
    }
    if (changed) {
      tile.subtitleText = subtitle;
      if (!icons) {
        label(tile.tree, tile.subtitle, {subtitle, colors.textMuted, width, x, y + 19, scale});
      }
    }
    tile.captionWidth = width;
    presentLabel(tile, tile.title);
    presentLabel(tile, tile.subtitle);
  }

  WindowSwitcher::Tile* WindowSwitcher::tileAt(double lx, double ly) const {
    for (const auto& tile : std::views::reverse(m_state->tiles)) {
      const auto& box = tile->current;
      if (lx >= box.x && lx < box.x + box.width && ly >= box.y && ly < box.y + box.height) {
        return tile.get();
      }
    }
    return nullptr;
  }

  void WindowSwitcher::hover(Tile* tile) {
    auto& s = *m_state;
    View* hovered = tile != nullptr ? tile->view : nullptr;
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
      if (over && entry->close == nullptr && entry->surfaceTree != nullptr) {
        const auto& box = entry->closeBox;
        label(
            entry->tree, entry->close,
            {.text = "×",
             .color = colors.textPrimary,
             .width = box.width,
             .x = box.x + box.width / 2,
             .y = box.y + box.height / 2,
             .scale = s.output->wlr()->scale}
        );
      }
      if (entry->close != nullptr) {
        wlr_scene_node_set_enabled(&entry->close->node, over);
        presentLabel(*entry, entry->close);
      }
    }
    m_hooks.pointer.cursorChanged();
  }

  void WindowSwitcher::handleButton(uint32_t button, bool pressed, double lx, double ly) {
    auto& s = *m_state;
    auto* tile = tileAt(lx, ly);
    if (tile == nullptr) {
      s.pressed = nullptr;
      if (pressed && !wlr_box_contains_point(&s.panelBox, lx, ly)) {
        cancel();
      }
      return;
    }
    if (button != BTN_LEFT && button != BTN_MIDDLE) {
      return;
    }
    const auto& box = tile->current;
    const bool close = button == BTN_MIDDLE
        || (tile->surfaceTree != nullptr
            && wlr_box_contains_point(
                &tile->closeBox, (lx - box.x) * tile->target.width / box.width,
                (ly - box.y) * tile->target.height / box.height
            ));
    if (pressed) {
      s.pressed = tile->view;
      s.closePressed = close;
      return;
    }
    if (std::exchange(s.pressed, nullptr) != tile->view || s.closePressed != close) {
      return;
    }
    if (close) {
      tile->view->role().close();
    } else {
      finish(tile->view);
    }
  }

  void WindowSwitcher::present() {
    const SceneUpdateBatch batch(m_state->tree->node);
    const double t = m_state->motion.current();
    for (const auto& tile : m_state->tiles) {
      tile->current = interpolatePreviewBox(tile->from, tile->to, t);
      const wlr_box box{pixels(tile->current.x), pixels(tile->current.y), tile->target.width, tile->target.height};
      auto* node = &tile->tree->node;
      wlr_scene_node_set_position(node, box.x, box.y);
      presentPreviewNode(node, box, tile->current);
    }
  }

  bool WindowSwitcher::tickAnimations(double nowMsec) {
    if (!isOpen()) {
      return false;
    }
    if (std::exchange(m_state->pendingLayout, false)) {
      layout();
    }
    if (m_state->motion.tick(nowMsec)) {
      m_state->motion.finishQuantizedSpringTail(std::ceil(m_state->motionPixels));
      present();
    }
    return m_state->motion.animating();
  }

  bool WindowSwitcher::hasActiveAnimations() const {
    return isOpen() && (m_state->pendingLayout || m_state->motion.animating());
  }

  bool WindowSwitcher::animatesOn(const DesktopOutput* output) const { return isOpen() && output == m_state->output; }

  bool WindowSwitcher::presentsLive(const View* view) const {
    return config().overview.switcher.style != SwitcherStyle::Icons
        && std::ranges::any_of(m_state->tiles, [view](const auto& tile) {
             return tile->view == view->attachment().root();
           });
  }

  void WindowSwitcher::refreshIcons(const View* changed) {
    const SceneUpdateBatch batch(m_state->tree->node);
    for (const auto& tile : m_state->tiles) {
      if (changed == nullptr || tile->view == changed) {
        updateTile(*tile);
      }
    }
  }

  void WindowSwitcher::onPresentationChanged(const View* view) {
    for (const auto& tile : m_state->tiles) {
      if (tile->view == view
          && view->minimize().minimized() != (tile->minimized != nullptr && tile->minimized->node.enabled)) {
        updateTile(*tile);
        return;
      }
    }
  }

  void WindowSwitcher::handleMotion(double lx, double ly) { hover(tileAt(lx, ly)); }

  void WindowSwitcher::handleAxisNotch(bool vertical, double direction) {
    if (vertical || config().overview.switcher.style != SwitcherStyle::Grid) {
      select(direction > 0 ? 1 : -1);
    }
  }

  void WindowSwitcher::handleTouchpadAxis(bool vertical, double delta) {
    if (!vertical && config().overview.switcher.style == SwitcherStyle::Grid) {
      return;
    }
    double& scroll = m_state->scroll;
    scroll = delta == 0 ? 0 : scroll + delta;
    if (std::abs(scroll) >= 24) {
      select(scroll > 0 ? 1 : -1);
      scroll = 0;
    }
  }

} // namespace umbriel
