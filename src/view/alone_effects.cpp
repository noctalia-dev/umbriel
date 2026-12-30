#include "view/alone_effects.h"

#include "config/config.h"
#include "view/view.h"
#include "workspace/workspace.h"

#include <optional>
#include <utility>

namespace umbriel {

  AloneEffects::AloneEffects(View& view) : m_view(view) {}

  // True when this window is in the workspace's only tiled column.
  bool AloneEffects::inLayout() const {
    return m_view.placement().tiled()
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->occupancy().aloneInLayout(&m_view);
  }

  bool AloneEffects::onlyWindow() const {
    return m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->occupancy().onlyWindow(&m_view);
  }

  // The difference between the alone and not-alone rules. Only the five size-related fields are kept: the others
  // are handled by the normal dynamic rules.
  ResolvedWindowRule AloneEffects::diff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other) {
    ResolvedWindowRule diff;
    if (alone.defaultFullscreen != other.defaultFullscreen) {
      diff.defaultFullscreen = alone.defaultFullscreen;
    }
    if (alone.defaultMaximizeToEdges != other.defaultMaximizeToEdges) {
      diff.defaultMaximizeToEdges = alone.defaultMaximizeToEdges;
    }
    if (alone.defaultMaximize != other.defaultMaximize) {
      diff.defaultMaximize = alone.defaultMaximize;
    }
    if (alone.defaultScrollingExtentPx != other.defaultScrollingExtentPx) {
      diff.defaultScrollingExtentPx = alone.defaultScrollingExtentPx;
    }
    if (alone.defaultScrollingExtent != other.defaultScrollingExtent) {
      diff.defaultScrollingExtent = alone.defaultScrollingExtent;
    }
    return diff;
  }

  // Applies one effect at a time, in the same order as at map time. Returns whether the effect was applied: if the
  // window is already there, or the layout cannot do it, nothing is claimed and leaving alone will not undo anything.
  // The exception is a state the opening configure seeded from these same rules, which this pass takes over.
  bool AloneEffects::applyDelta(const ResolvedWindowRule& delta) {
    if (delta.defaultFullscreen && *delta.defaultFullscreen) {
      if (m_view.role().scheduledFullscreen() && m_openingSeed != Seed::Fullscreen) {
        return false;
      }
      m_view.fullscreen().set(true);
      m_action = Action::Fullscreen;
      return true;
    }
    if (delta.defaultMaximizeToEdges && *delta.defaultMaximizeToEdges) {
      if ((m_view.maximize().toEdges() && m_openingSeed != Seed::MaximizeToEdges)
          || m_view.role().scheduledFullscreen()) {
        return false;
      }
      m_view.maximize().setToEdges(true);
      m_action = Action::MaximizeToEdges;
      return true;
    }
    if (!m_view.opening().parented() && delta.defaultMaximize && *delta.defaultMaximize) {
      if (m_view.role().scheduledMaximized() && m_openingSeed != Seed::Maximize) {
        return false;
      }
      m_view.maximize().set(true);
      m_action = Action::Maximize;
      return true;
    }
    if ((delta.defaultScrollingExtentPx || delta.defaultScrollingExtent)
        && m_view.ownWorkspace() != nullptr
        && !m_view.role().scheduledFullscreen()
        && !m_view.maximize().toEdges()
        && !m_view.role().scheduledMaximized()) {
      if (const std::optional<double> current = m_view.ownWorkspace()->columnWidthFraction(m_view)) {
        // Pixel rules take precedence over fraction rules
        if (delta.defaultScrollingExtentPx) {
          if (*delta.defaultScrollingExtentPx != *current) {
            m_savedWidthFrac = current;
            m_view.ownWorkspace()->setColumnExtent(m_view, delta.defaultScrollingExtentPx, std::nullopt);
            m_action = Action::Width;
            return true;
          }
        } else if (delta.defaultScrollingExtent) {
          if (*delta.defaultScrollingExtent != *current) {
            m_savedWidthFrac = current;
            m_view.ownWorkspace()->setColumnExtent(m_view, std::nullopt, delta.defaultScrollingExtent);
            m_action = Action::Width;
            return true;
          }
        }
        m_savedWidthFrac = m_view.ownWorkspace()->defaultColumnWidthFraction();
        m_action = Action::Width;
        return true;
      }
    }
    return false;
  }

  bool AloneEffects::ownsMaximize() const {
    return m_active && (m_action == Action::MaximizeToEdges || m_action == Action::Maximize);
  }

  void AloneEffects::reset() {
    m_active = false;
    m_action = Action::None;
    m_lastDelta = {};
    m_savedWidthFrac.reset();
    m_openingSeed = Seed::None;
  }

  // Undoes the effect that was applied. For the width, the value saved before is restored, it is cleared even when
  // the window no longer has a column (the layout changed).
  void AloneEffects::revert() {
    switch (m_action) {
    case Action::Fullscreen:
      if (m_view.role().scheduledFullscreen()) {
        m_view.fullscreen().set(false);
      }
      break;
    case Action::MaximizeToEdges:
      if (m_view.maximize().toEdges()) {
        m_view.maximize().setToEdges(false);
      }
      break;
    case Action::Maximize:
      if (m_view.role().scheduledMaximized() && !m_view.maximize().toEdges()) {
        m_view.maximize().set(false);
      }
      break;
    case Action::Width:
      if (m_view.ownWorkspace() != nullptr) {
        if (m_view.ownWorkspace()->columnWidthFraction(m_view)) {
          const std::optional<double> notAloneWidth = m_view.rules().resolveWithAlone(false).defaultScrollingExtent;
          m_view.ownWorkspace()->setColumnExtent(
              m_view, std::nullopt,
              notAloneWidth.value_or(m_savedWidthFrac.value_or(m_view.ownWorkspace()->defaultColumnWidthFraction()))
          );
        }
        m_savedWidthFrac.reset();
      }
      break;
    case Action::None:
      break;
    }
    m_action = Action::None;
  }

  void AloneEffects::releaseColumnWide() {
    if (!m_active || m_view.ownWorkspace() == nullptr) {
      return;
    }
    if (m_action != Action::Maximize && m_action != Action::Width) {
      return;
    }
    const int column = m_view.ownWorkspace()->layout().columnOf(&m_view);
    if (column < 0) {
      return;
    }
    const auto& views = m_view.ownWorkspace()->layout().columns()[static_cast<size_t>(column)].views;
    if (views.size() <= 1) {
      return;
    }
    // toggleFloating unmaximizes, then re-maximizes the float; keep it owned for the alone pass.
    const bool maximizeAlreadyUndone =
        m_action == Action::Maximize && (!m_view.role().scheduledMaximized() || m_view.maximize().toEdges());
    if (!maximizeAlreadyUndone) {
      revert();
      m_active = false;
      m_lastDelta = {};
    }
    // The column survives, so its peers can reapply their own effects.
    for (View* other : views) {
      if (other != &m_view) {
        other->alone().m_lastDelta = {};
      }
    }
  }

  // Called by the workspace whenever the tiled columns change, or on a config reload. The dynamic rules come first, so
  // `match.is_only_window` lands with them. If the window leaves the only column, the applied effect is undone. While
  // alone, the settings are only re-applied when the effective ones changed; gaining or losing a peer in the column
  // changes them too, because fullscreen and maximize-to-edges stop being applicable.
  bool AloneEffects::stateChanged() {
    if (!m_view.mapped() || m_view.ownWorkspace() == nullptr) {
      return false;
    }
    m_view.ruleEffects().refreshState();
    const bool alone = inLayout();
    const bool soleTiled = m_view.ownWorkspace()->occupancy().onlyTile(&m_view);
    if (!alone) {
      if (!m_active) {
        // The window may become alone again with the same rules, so the old answer must not suppress that pass.
        m_lastDelta = ResolvedWindowRule{};
        return false;
      }
      revert();
      m_lastDelta = ResolvedWindowRule{};
      m_active = false;
      m_view.ownWorkspace()->ensureFocusedVisible();
      return true;
    }
    ResolvedWindowRule delta = diff(m_view.rules().resolved(), m_view.rules().resolveWithAlone(false));
    // A column can hold several windows. Fullscreen and maximize-to-edges cover the output, so they still need the
    // window to be the only tile; maximize and the scrolling extent belong to the whole column and stay applicable.
    if (!soleTiled) {
      delta.defaultFullscreen.reset();
      delta.defaultMaximizeToEdges.reset();
    }
    if (delta == m_lastDelta) {
      return false;
    }
    bool changed = false;
    if (m_active) {
      revert();
      changed = true;
    }
    const bool applied = applyDelta(delta);
    m_lastDelta = std::move(delta);
    m_active = applied;
    return changed || applied;
  }

  // The alone rules can name the column the window opens in, and the attach must know that name before it looks for
  // the column, so a peer opening through the same name finds this window.
  void AloneEffects::registerOpeningColumn() {
    if (m_view.ownWorkspace() == nullptr
        || !m_view.placement().tiled()
        || m_view.ownWorkspace()->layoutMode() == LayoutMode::Stacking) {
      return;
    }
    const ResolvedWindowRule alone = m_view.rules().resolveWithAlone(true);
    if (m_view.ownWorkspace()->occupancy().wouldBeAlone(
            &m_view, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
        )) {
      m_view.openingRules().setColumn(alone.defaultScrollingColumn, alone.defaultScrollingColumnOrder);
    }
  }

  // The opening configure states a window that will be in the only tiled column from its alone rules, before the view
  // is in the layout. Now that it is, notifyAloneStateChanged hands that state to the alone effect, so leaving alone
  // undoes it again. The seed is single-use: a later pass must not take over a state the user or the client chose.
  void AloneEffects::settleOpening() {
    // Restored maximize only steals alone ownership when the compositor honors it. Otherwise the alone rule owns the
    // state like any other window, and the client's session flag is ignored.
    const bool maximizedSeed = m_openingSeed == Seed::MaximizeToEdges || m_openingSeed == Seed::Maximize;
    const bool clientRequested = m_openingSeed == Seed::Fullscreen
        ? m_view.role().requestedFullscreen()
        : maximizedSeed && m_view.role().requestedMaximized() && config().general.honorRestoredMaximize;
    const bool soleTiled = m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->occupancy().onlyTile(&m_view);
    if (clientRequested) {
      // The client has asked for the state itself since the opening configure, so it owns it.
      m_openingSeed = Seed::None;
    } else if (!inLayout()) {
      // Another column reached the workspace first, so nothing owns the seeded state: neither the client nor the
      // window's not-alone rules. The arrange the attach marked carries the tiled size.
      if (m_openingSeed == Seed::Fullscreen) {
        m_view.fullscreen().set(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_openingSeed == Seed::MaximizeToEdges) {
        m_view.maximize().setToEdges(false);
      } else if (m_openingSeed == Seed::Maximize) {
        m_view.maximize().set(false);
      }
    } else if (!soleTiled) {
      // Another window joined the column. The output-covering states no longer apply, while a maximized column and
      // its extent do.
      if (m_openingSeed == Seed::Fullscreen) {
        m_view.fullscreen().set(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_openingSeed == Seed::MaximizeToEdges) {
        m_view.maximize().setToEdges(false);
      }
    }
    stateChanged();
    m_openingSeed = Seed::None;
  }

} // namespace umbriel
