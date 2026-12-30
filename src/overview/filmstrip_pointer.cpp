#include "overview/filmstrip_pointer.h"

#include "config/config.h"
#include "core/drag_threshold.h"
#include "overview/card.h"
#include "overview/card_drag.h"
#include "overview/filmstrip_navigation.h"
#include "overview/hooks.h"
#include "overview/output_presentation.h"
#include "overview/preview_hits.h"
#include "overview/stage.h"
#include "view/view.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace umbriel {

  namespace {
    // Pointer travel that promotes a middle- or right-button press into a pan.
    constexpr double kPanThreshold = 10.0;
    constexpr double kPanRowStep = 105.0;
  } // namespace

  FilmstripPointer::FilmstripPointer(
      OverviewStage& stage, CardDrag& drag, FilmstripNavigation& navigation, const OverviewHooks& hooks
  )
      : m_stage(stage), m_drag(drag), m_navigation(navigation), m_hooks(hooks) {}

  void FilmstripPointer::reset() {
    m_press = {};
    endPan();
  }

  void FilmstripPointer::forget(const View* view) {
    cardGone(view);
    if (m_press.tab == view) {
      m_press.tab = nullptr;
    }
    forgetPanned(view);
  }

  void FilmstripPointer::forgetPanned(const View* view) {
    if (m_pan.card == view) {
      m_pan.card = nullptr;
    }
  }

  void FilmstripPointer::cardGone(const View* view) {
    if (m_press.card == view) {
      m_press.card = nullptr;
    }
  }

  void FilmstripPointer::endPanOn(const View* view) {
    if (m_pan.card == view) {
      endPan();
    }
  }

  void FilmstripPointer::leave(const OutputPresentation& output) {
    if (const OverviewCard* card = m_stage.card(m_press.card); card != nullptr && &card->owner() == &output) {
      m_press.card = nullptr;
    }
    if (m_pan.output == &output.output()) {
      endPan();
    }
  }

  std::optional<OverviewLanding>
  FilmstripPointer::button(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec) {
    if (!pressed) {
      if (button == m_pan.button) {
        View* closing = button == BTN_MIDDLE && !m_pan.moving ? m_pan.card : nullptr;
        if (std::exchange(m_pan.scrolling, false)) {
          // A release settles the strip; endPan() cancels whatever is still running.
          m_hooks.stripScroll.end(false, timeMsec);
        }
        endPan();
        if (closing != nullptr && closing->mapped()) {
          closing->role().close();
        }
        return std::nullopt;
      }
      return button == BTN_LEFT ? releaseLeft(lx, ly) : std::nullopt;
    }

    if (button == BTN_MIDDLE || (button == BTN_RIGHT && config().overview.rightButtonPan)) {
      // Keep the original press and its target until that button is released.
      if (!panning()) {
        beginPan(button, lx, ly);
      }
      return std::nullopt;
    }
    if (button != BTN_LEFT) {
      return std::nullopt;
    }
    if (const OverviewCard* target = closeButtonAt(m_stage, lx, ly)) {
      // A press on a close button closes on release over the same button; it never selects or drags the card.
      m_stage.pressClose(&target->view());
      return std::nullopt;
    }

    m_press = {.x = lx, .y = ly};
    if (const OverviewCard* card = cardAt(m_stage, lx, ly)) {
      m_press.card = &card->view();
    } else {
      const auto hit = rowAt(m_stage, lx, ly, RowReach::Preview);
      m_press.workspace = hit ? hit->workspace : nullptr;
      m_press.tab = previewTabAt(m_stage, lx, ly);
    }
    return std::nullopt;
  }

  std::optional<OverviewLanding> FilmstripPointer::releaseLeft(double lx, double ly) {
    if (View* closing = m_stage.pressedClose()) {
      if (const OverviewCard* target = closeButtonAt(m_stage, lx, ly);
          target != nullptr && &target->view() == closing && closing->mapped()) {
        closing->role().close();
      }
      m_stage.pressClose(nullptr);
      return std::nullopt;
    }
    if (m_drag.active()) {
      m_drag.end(true);
      return std::nullopt;
    }
    const Press press = std::exchange(m_press, {});
    if (press.card != nullptr && press.card->mapped()) {
      return OverviewLanding{press.card->workspace(), press.card, false};
    }
    // The pressed row may have been pruned or lost its output while the button was held.
    if (m_stage.holdsRow(press.workspace)) {
      return OverviewLanding{press.workspace, press.tab != nullptr ? press.tab : press.workspace->focusedView(), false};
    }
    return std::nullopt;
  }

  void FilmstripPointer::motion(double lx, double ly, uint32_t timeMsec) {
    if (panning()) {
      movePan(lx, ly, timeMsec);
      return;
    }
    if (m_drag.active()) {
      m_drag.move(lx, ly);
      return;
    }
    OverviewCard* card = m_press.card != nullptr ? m_stage.card(m_press.card) : nullptr;
    if (card == nullptr || std::hypot(lx - m_press.x, ly - m_press.y) < kDragThreshold) {
      return;
    }
    // `block_move`: the drag never starts, so the release acts as the card click it would have been.
    if (!card->view().mapped() || card->view().rules().resolved().blockMove.value_or(false)) {
      return;
    }
    const Press press = std::exchange(m_press, {});
    m_drag.begin(*card, press.x, press.y);
    m_drag.move(lx, ly);
  }

  // -: panning

  void FilmstripPointer::beginPan(uint32_t button, double lx, double ly) {
    const OverviewCard* card = cardAt(m_stage, lx, ly);
    const auto hit = card == nullptr ? rowAt(m_stage, lx, ly, RowReach::Preview) : std::nullopt;
    const Workspace* workspace = card != nullptr ? card->view().workspace() : hit ? hit->workspace : nullptr;
    m_pan = {
        .button = button,
        .card = card != nullptr ? &card->view() : nullptr,
        .output = workspace != nullptr && workspace->group() != nullptr ? workspace->group()->output() : nullptr,
        .x = lx,
        .y = ly,
    };
  }

  void FilmstripPointer::movePan(double lx, double ly, uint32_t timeMsec) {
    const OutputPresentation* output = m_stage.on(m_pan.output);
    const WorkspaceGroup* group = output != nullptr ? output->group() : nullptr;
    const bool horizontal = group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal;
    const double dx = lx - m_pan.x;
    const double dy = ly - m_pan.y;
    if (!m_pan.moving) {
      if (dx * dx + dy * dy < kPanThreshold * kPanThreshold) {
        return;
      }
      m_pan.moving = true;
      // Travel across the workspace axis pans the strip; travel along it steps rows.
      m_pan.acrossRows = (std::abs(dx) > std::abs(dy)) != horizontal;
      m_pan.scrolling = m_pan.acrossRows && m_hooks.stripScroll.begin(m_pan.x, m_pan.y);
      if (m_pan.scrolling) {
        m_hooks.stripScroll.update(dx, dy, timeMsec);
      }
      m_hooks.pointer.cursorChanged();
      m_pan.x = lx;
      m_pan.y = ly;
      return;
    }
    m_pan.x = lx;
    m_pan.y = ly;
    if (m_pan.acrossRows) {
      if (m_pan.scrolling) {
        m_hooks.stripScroll.update(dx, dy, timeMsec);
      }
      return;
    }
    m_pan.travel += horizontal ? dx : dy;
    while (std::abs(m_pan.travel) >= kPanRowStep) {
      const int sign = m_pan.travel < 0 ? -1 : 1;
      m_pan.travel -= sign * kPanRowStep;
      m_navigation.selectRelative(-sign, m_pan.output);
    }
  }

  void FilmstripPointer::endPan() {
    const Pan pan = std::exchange(m_pan, {});
    if (pan.scrolling) {
      m_hooks.stripScroll.end(true, 0);
    }
    if (pan.moving) {
      m_hooks.pointer.cursorChanged();
    }
  }

} // namespace umbriel
