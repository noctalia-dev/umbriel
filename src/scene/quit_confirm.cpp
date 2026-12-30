#include "scene/quit_confirm.h"

#include "config/config.h"
#include "core/color.h"
#include "scene/border_rect.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace {

  constexpr int kPadding = 22;
  constexpr int kBorderWidth = 2;
  constexpr int kDefaultMaxWidth = 800;
  constexpr int kAbsMaxWidth = 960;
  constexpr int kMargin = 24;

} // namespace

namespace umbriel {

  QuitConfirm::QuitConfirm(const DesktopOutputs& outputs, wlr_scene_tree* parent)
      : m_outputs(outputs), m_parent(parent), m_content(Question{}) {}

  QuitConfirm::~QuitConfirm() { hide(); }

  void QuitConfirm::show(Question question) {
    m_content = std::move(question);
    render();
  }

  void QuitConfirm::showShortcuts(
      std::string_view application, std::span<const GlobalShortcutRegistration> shortcuts, bool editing
  ) {
    m_content = ShortcutReview{
        .application = std::string(application),
        .shortcuts = {shortcuts.begin(), shortcuts.end()},
        .editing = editing,
        .layout = {},
    };
    render();
  }

  bool QuitConfirm::updateLayout(ShortcutReview& review) const {
    wlr_output* output = m_outputs.preferredWlr();
    const DesktopOutput* owner = DesktopOutput::from(output);
    if (output == nullptr || owner == nullptr || !output->enabled) {
      review.layout.reset();
      review.page = 0;
      return true;
    }
    const auto area = owner->usableArea();
    const std::array bounds{area.x, area.y, area.width, area.height};
    const double scale = output->scale;
    if (review.layout && review.output == output && review.area == bounds && review.scale == scale) {
      return false;
    }
    review.output = output;
    review.area = bounds;
    review.scale = scale;
    review.page = 0;
    review.layout = layoutShortcutApproval(
        review.application, review.shortcuts, area.width - 2 * kMargin, area.height - 2 * kMargin,
        std::max(1.0, std::ceil(scale)), review.editing
    );
    return true;
  }

  bool QuitConfirm::refreshShortcuts() {
    auto* review = std::get_if<ShortcutReview>(&m_content);
    if (review == nullptr || !updateLayout(*review)) {
      return false;
    }
    render();
    return true;
  }

  bool QuitConfirm::shortcutPageFinal() const {
    const auto* review = std::get_if<ShortcutReview>(&m_content);
    return review != nullptr && review->layout && review->layout->pages.at(review->page).final;
  }

  size_t QuitConfirm::shortcutPage() const {
    const auto* review = std::get_if<ShortcutReview>(&m_content);
    return review != nullptr ? review->page : 0;
  }

  size_t QuitConfirm::shortcutPages() const {
    const auto* review = std::get_if<ShortcutReview>(&m_content);
    return review != nullptr && review->layout ? review->layout->pages.size() : 0;
  }

  void QuitConfirm::advanceShortcutPage() {
    auto* review = std::get_if<ShortcutReview>(&m_content);
    if (review == nullptr || !review->layout || shortcutPageFinal()) {
      return;
    }
    ++review->page;
    render();
  }

  void QuitConfirm::hide() {
    destroyPanel();
    m_content = Question{};
  }

  bool QuitConfirm::relayout() {
    if (m_tree == nullptr) {
      return false;
    }
    render();
    return !visible();
  }

  void QuitConfirm::destroyPanel() {
    if (m_tree != nullptr) {
      m_shadow.reset();
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
    }
  }

  void QuitConfirm::render() {
    destroyPanel();
#ifdef UMBRIEL_HARNESS
    if (m_failForTest) {
      return;
    }
#endif
    if (auto* review = std::get_if<ShortcutReview>(&m_content)) {
      renderReview(*review);
    } else {
      renderQuestion(std::get<Question>(m_content));
    }
  }

  void QuitConfirm::renderQuestion(const Question& question) {
    // Determine output scale and dimensions.
    wlr_output* output = m_outputs.preferredWlr();
    double scale = 1.0;
    int outputLogicalWidth = 0;
    wlr_box outputBox{};
    bool haveOutput = false;
    if (output != nullptr) {
      scale = std::max(1.0, std::ceil(static_cast<double>(output->scale)));
      wlr_output_layout_get_box(m_outputs.layout(), output, &outputBox);
      outputLogicalWidth = outputBox.width;
      haveOutput = true;
    }

    int maxTextWidth = kDefaultMaxWidth;
    if (outputLogicalWidth > 0) {
      maxTextWidth = std::min(outputLogicalWidth - 80, kAbsMaxWidth);
      maxTextWidth = std::max(maxTextWidth, 200);
    }

    const auto& colors = config().colors;
    TextBufferResult rendered = renderTextBuffer({
        .markup = std::format(
            "<span size='14pt' weight='bold' foreground='{}'>{}</span>\n<span foreground='{}'>{}</span>",
            rgbaHex(question.destructive ? colors.error : colors.warning), escapeMarkup(question.heading),
            rgbaHex(colors.textPrimary), escapeMarkup(question.detail)
        ),
        .font = "monospace 11",
        .maxWidth = maxTextWidth,
        .padding = kPadding,
        .scale = scale,
        .bgR = 0.0,
        .bgG = 0.0,
        .bgB = 0.0,
        .bgA = 0.0,
    });
    if (rendered.buffer == nullptr) {
      return;
    }

    renderPanel(rendered, outputBox, haveOutput, question.destructive);
  }

  void QuitConfirm::renderReview(ShortcutReview& review) {
    updateLayout(review);
    if (!review.layout) {
      return;
    }
    auto params = review.layout->pageParams(review.page);
    params.markup = std::format("<span foreground='{}'>{}</span>", rgbaHex(config().colors.textPrimary), params.markup);
    auto rendered = renderTextBuffer(params);
    if (rendered.buffer == nullptr) {
      return;
    }
    if (rendered.logicalWidth > review.layout->width || rendered.logicalHeight > review.layout->height) {
      wlr_buffer_drop(rendered.buffer);
      return;
    }
    const wlr_box area{review.area[0], review.area[1], review.area[2], review.area[3]};
    renderPanel(rendered, area, true, false);
  }

  void
  QuitConfirm::renderPanel(TextBufferResult rendered, const wlr_box& outputBox, bool haveOutput, bool destructive) {
    m_tree = wlr_scene_tree_create(m_parent);
    if (m_tree == nullptr) {
      wlr_buffer_drop(rendered.buffer);
      return;
    }
    const auto& colors = config().colors;
    const auto& accent = destructive ? colors.error : colors.warning;

    // Shadow, colored border, rounded panel, then text.
    const int cornerRadius = config().appearance.cornerRadius;
    m_shadow.update(m_tree, rendered.logicalWidth, rendered.logicalHeight, kBorderWidth, cornerRadius);

    float borderColor[4]{};
    premultiplied(borderColor, accent, 1.0F);
    wlr_scene_border* panelBorder = wlr_scene_border_create(m_tree, borderColor, borderColor);
    if (panelBorder == nullptr) {
      wlr_buffer_drop(rendered.buffer);
      destroyPanel();
      return;
    }
    applyBorderGeometry(
        panelBorder, makeBorderRing(rendered.logicalWidth, rendered.logicalHeight, {cornerRadius, kBorderWidth}),
        kBorderWidth, 0
    );

    float panelColor[4]{};
    premultiplied(panelColor, colors.background, 1.0F);
    wlr_scene_rect* panelRect =
        wlr_scene_rect_create(m_tree, rendered.logicalWidth, rendered.logicalHeight, panelColor);
    if (panelRect == nullptr) {
      wlr_buffer_drop(rendered.buffer);
      destroyPanel();
      return;
    }
    wlr_scene_rect_set_corner_radius(panelRect, nestedRadius(cornerRadius, kBorderWidth));
    (void)panelRect;

    wlr_scene_buffer* sceneBuf = wlr_scene_buffer_create(m_tree, rendered.buffer);
    wlr_buffer_drop(rendered.buffer); // scene holds the lock
    if (sceneBuf != nullptr) {
      // Map device-pixel buffer to logical output size; pass clicks through
      // (the click-cancel is global in Cursor::handleButton).
      wlr_scene_buffer_set_dest_size(sceneBuf, rendered.logicalWidth, rendered.logicalHeight);
      sceneBuf->point_accepts_input = [](wlr_scene_buffer*, double*, double*) -> bool { return false; };
    } else {
      destroyPanel();
      return;
    }

    // Position: centered on both axes of the preferred output.
    if (haveOutput) {
      const int x = outputBox.x + (outputBox.width - rendered.logicalWidth) / 2;
      const int y = outputBox.y + (outputBox.height - rendered.logicalHeight) / 2;
      wlr_scene_node_set_position(&m_tree->node, x, y);
    } else {
      wlr_scene_node_set_position(&m_tree->node, kMargin, kMargin);
    }
  }

} // namespace umbriel
