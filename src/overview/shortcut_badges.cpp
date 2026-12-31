#include "overview/shortcut_badges.h"

#include "config/config.h"
#include "overview/card.h"
#include "overview/output_presentation.h"
#include "overview/shortcut_labels.h"
#include "overview/spread.h"
#include "overview/stage.h"
#include "overview/zoom.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>
#include <utility>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {

  namespace {
    char asciiLower(char character) {
      return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
    }

    char shortcutCharacter(uint32_t keysym) {
      if (keysym >= XKB_KEY_KP_0 && keysym <= XKB_KEY_KP_9) {
        return static_cast<char>('0' + (keysym - XKB_KEY_KP_0));
      }
      const xkb_keysym_t lowered = xkb_keysym_to_lower(keysym);
      return lowered >= 0x21 && lowered <= 0x7E ? static_cast<char>(lowered) : '\0';
    }

    bool startsWith(std::string_view label, std::string_view typed) {
      return label.size() >= typed.size() && std::ranges::equal(label.substr(0, typed.size()), typed, {}, asciiLower);
    }

    template <typename Visit> void forEachCard(const OverviewStage& stage, Visit&& visit) {
      for (const auto& output : stage.outputs()) {
        for (const auto& card : output->cards()) {
          visit(*card);
        }
      }
    }

    template <typename Match> OverviewCard* findCard(const OverviewStage& stage, Match&& match) {
      for (const auto& output : stage.outputs()) {
        for (const auto& card : output->cards()) {
          if (match(*card)) {
            return card.get();
          }
        }
      }
      return nullptr;
    }
  } // namespace

  void ShortcutBadges::reset() {
    m_typed.clear();
    m_assignments.clear();
    m_capacity = 0;
  }

  void ShortcutBadges::forget(const View* view) {
    std::erase_if(m_assignments, [view](const Assignment& assignment) { return assignment.view == view; });
  }

  void ShortcutBadges::reassign() {
    m_typed.clear();
    m_dirty = true;
  }

  void ShortcutBadges::setLabel(OverviewCard& card, std::string label) const {
    card.badge().setLabel(std::move(label), m_stage.drawnOn(card));
  }

  void ShortcutBadges::update() {
    if (!std::exchange(m_dirty, false)) {
      return;
    }
    if (!m_stage.zoom().open() || !config().overview.shortcuts || config().overview.shortcutKeys.size() < 2) {
      forEachCard(m_stage, [this](OverviewCard& card) { setLabel(card, {}); });
      return;
    }
    const std::vector<OverviewCard*> cards = readingOrder();
    assign(cards);
    for (OverviewCard* card : cards) {
      setLabel(*card, assignmentFor(&card->view())->label);
    }
    forEachCard(m_stage, [this, &cards](OverviewCard& card) {
      if (std::ranges::find(cards, &card) == cards.end()) {
        setLabel(card, {});
      }
    });
  }

  std::vector<OverviewCard*> ShortcutBadges::readingOrder() const {
    if (const Spread* spread = m_stage.spread()) {
      return {spread->order().begin(), spread->order().end()};
    }
    std::vector<OverviewCard*> order;
    const OutputPresentation* preferred = m_stage.on(m_stage.scene().outputs.preferred());
    if (preferred != nullptr) {
      appendInReadingOrder(*preferred, order);
    }
    for (const auto& output : m_stage.outputs()) {
      if (output.get() != preferred) {
        appendInReadingOrder(*output, order);
      }
    }
    return order;
  }

  void ShortcutBadges::appendInReadingOrder(const OutputPresentation& output, std::vector<OverviewCard*>& order) {
    const double zoom = OverviewZoom::settled();
    const auto metrics = output.metrics(zoom);
    const WorkspaceGroup* group = output.group();
    if (!metrics || group == nullptr) {
      return;
    }
    const double scroll = output.scroll().target();
    std::vector<size_t> visible;
    visible.reserve(group->workspaceCount());
    for (size_t row = 0; row < group->workspaceCount(); ++row) {
      const wlr_box preview = metrics->previewBox(scroll, row);
      wlr_box shown{};
      if (wlr_box_intersection(&shown, &preview, &metrics->outputBox)) {
        visible.push_back(row);
      }
    }
    std::ranges::stable_sort(visible, {}, [scroll](size_t row) { return std::abs(static_cast<double>(row) - scroll); });

    struct Positioned {
      OverviewCard* card = nullptr;
      int x = 0;
      int y = 0;
    };
    // Traverse along the scrolling axis first: it is the axis cards are laid out on.
    const bool horizontalWorkspaces = metrics->horizontal();
    for (const size_t row : visible) {
      const wlr_box preview = metrics->previewBox(scroll, row);
      std::vector<Positioned> cards;
      for (const auto& card : output.cards()) {
        const View& view = card->view();
        if (card->row() != row || !view.mapped() || view.tabHidden() || view.layoutCovered()) {
          continue;
        }
        cards.push_back(
            {.card = card.get(),
             .x = preview.x + static_cast<int>(std::lround((view.motion().targetX() - metrics->outputBox.x) * zoom)),
             .y = preview.y + static_cast<int>(std::lround((view.motion().targetY() - metrics->outputBox.y) * zoom))}
        );
      }
      std::ranges::stable_sort(cards, {}, [horizontalWorkspaces](const Positioned& item) {
        return horizontalWorkspaces ? std::tuple{item.y, item.x} : std::tuple{item.x, item.y};
      });
      std::ranges::transform(cards, std::back_inserter(order), &Positioned::card);
    }
  }

  ShortcutBadges::Assignment* ShortcutBadges::assignmentFor(const View* view) {
    const auto assignment = std::ranges::find(m_assignments, view, &Assignment::view);
    return assignment != m_assignments.end() ? &*assignment : nullptr;
  }

  void ShortcutBadges::assign(std::span<OverviewCard* const> cards) {
    for (const OverviewCard* card : cards) {
      if (assignmentFor(&card->view()) == nullptr) {
        m_assignments.push_back({.view = &card->view(), .label = {}});
      }
    }

    m_capacity = std::max(m_capacity, m_assignments.size());
    const std::vector<std::string> labels = shortcutLabels(m_capacity, config().overview.shortcutKeys);
    std::vector<bool> used(labels.size(), false);
    for (Assignment& assignment : m_assignments) {
      const auto index = static_cast<size_t>(std::ranges::find(labels, assignment.label) - labels.begin());
      if (index == labels.size() || used[index]) {
        assignment.label.clear();
      } else {
        used[index] = true;
      }
    }
    size_t next = 0;
    for (Assignment& assignment : m_assignments) {
      if (!assignment.label.empty()) {
        continue;
      }
      while (next < used.size() && used[next]) {
        ++next;
      }
      if (next == labels.size()) {
        break;
      }
      assignment.label = labels[next];
      used[next] = true;
    }
  }

  void ShortcutBadges::showTyped() {
    forEachCard(m_stage, [this](OverviewCard& card) {
      const std::string& label = card.badge().label();
      if (!label.empty()) {
        card.badge().setTyped(
            startsWith(label, m_typed) ? std::optional(m_typed.size()) : std::nullopt, m_stage.drawnOn(card)
        );
      }
    });
    m_stage.layout();
  }

  void ShortcutBadges::clearTyped() {
    m_typed.clear();
    showTyped();
  }

  OverviewKeyResult ShortcutBadges::handleKey(uint32_t keysym) {
    if (!config().overview.shortcuts) {
      return {};
    }
    if (typing() && keysym == XKB_KEY_BackSpace) {
      m_typed.pop_back();
      showTyped();
      return {.handled = true};
    }
    if (typing() && keysym == XKB_KEY_Escape) {
      clearTyped();
      return {.handled = true};
    }

    const char character = shortcutCharacter(keysym);
    if (character == '\0' || !std::ranges::contains(config().overview.shortcutKeys, character, asciiLower)) {
      return {};
    }

    // A key that continues no label starts over as the first of one.
    std::string candidate = m_typed + character;
    for (int attempt = 0; attempt < 2; ++attempt) {
      const auto matches = [&candidate](const OverviewCard& card) {
        return startsWith(card.badge().label(), candidate);
      };
      if (const OverviewCard* card = findCard(m_stage, [&](const OverviewCard& item) {
            return item.badge().label().size() == candidate.size() && matches(item) && item.view().mapped();
          })) {
        View& view = card->view();
        return {.handled = true, .landing = OverviewLanding{view.workspace(), &view, true}};
      }
      if (findCard(m_stage, matches) != nullptr) {
        m_typed = candidate;
        showTyped();
        return {.handled = true};
      }
      if (m_typed.empty()) {
        break;
      }
      m_typed.clear();
      candidate.assign(1, character);
    }

    clearTyped();
    return {};
  }

} // namespace umbriel
