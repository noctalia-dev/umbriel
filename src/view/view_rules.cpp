#include "config/config.h"
#include "config/resolve_rules.h"
#include "config/store.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "view/capture_sessions.h"
#include "view/client_frames.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/view_internal.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");

    template <typename T>
    bool unseenInitialRuleValue(
        const std::optional<T>& current, const std::vector<ResolvedWindowRule>& history,
        const std::optional<T> ResolvedWindowRule::* member
    ) {
      return current.has_value() && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
               return previous.*member == current;
             });
    }

    bool unseenInitialExtentValue(
        const std::optional<int>& currentPixels, const std::optional<double>& currentFraction,
        const std::vector<ResolvedWindowRule>& history, const std::optional<int> ResolvedWindowRule::* pixelsMember,
        const std::optional<double> ResolvedWindowRule::* fractionMember
    ) {
      if (currentPixels) {
        return std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
          return previous.*pixelsMember == currentPixels;
        });
      }
      return currentFraction.has_value() && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
               return !(previous.*pixelsMember).has_value() && previous.*fractionMember == currentFraction;
             });
    }
  } // namespace

  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  // True when this window is in the workspace's only tiled column.
  bool View::isAloneInLayout() const { return m_tiled && m_workspace != nullptr && m_workspace->isAloneInLayout(this); }

  // True when nothing else occupies the workspace, a float counting as much as a tile.
  bool View::isOnlyWindowOnWorkspace() const { return m_workspace != nullptr && m_workspace->isOnlyVisibleView(this); }

  std::optional<OutputIdentity> View::ruleOutputIdentity(const DesktopOutput* output) const {
    const DesktopOutput* target = output != nullptr ? output : currentOutput();
    if (target == nullptr) {
      return std::nullopt;
    }
    return target->identity();
  }

  std::optional<std::string_view> View::initialTitle() const { return m_mapped ? m_initialTitle : ruleText(title()); }

  // Reads the rules with the alone state forced either way, so the alone effect knows what it should change, and so
  // the opening configure can read the alone rules while the view is not in the layout yet.
  ResolvedWindowRule View::resolveRulesWithAlone(bool alone, const DesktopOutput* output) const {
    WindowRuleState state = ruleState();
    state.alone = alone;
    const std::optional<OutputIdentity> identity = ruleOutputIdentity(output);
    return resolveWindowRules(
        config(),
        {.appId = ruleText(appId()),
         .title = ruleText(title()),
         .xdgTag = m_xdgTag,
         .contentType = m_contentType,
         .state = state,
         .output = identity ? &*identity : nullptr,
         .initialTitle = initialTitle(),
         .sandboxEngine = m_sandboxEngine},
        m_services.session.state.uptimeMs()
    );
  }

  // The difference between the alone and not-alone rules. Only the five size-related fields are kept: the others
  // are handled by the normal dynamic rules.
  ResolvedWindowRule View::aloneRuleDiff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other) const {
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
  bool View::applyAloneRuleEffects(const ResolvedWindowRule& delta) {
    if (delta.defaultFullscreen && *delta.defaultFullscreen) {
      if (scheduledFullscreen() && m_alone.openingSeed != AloneSeed::Fullscreen) {
        return false;
      }
      setFullscreen(true);
      m_alone.action = AloneAction::Fullscreen;
      return true;
    }
    if (delta.defaultMaximizeToEdges && *delta.defaultMaximizeToEdges) {
      if ((m_maximizedToEdges && m_alone.openingSeed != AloneSeed::MaximizeToEdges) || scheduledFullscreen()) {
        return false;
      }
      setMaximizedToEdges(true);
      m_alone.action = AloneAction::MaximizeToEdges;
      return true;
    }
    if (!openingParented() && delta.defaultMaximize && *delta.defaultMaximize) {
      if (scheduledMaximized() && m_alone.openingSeed != AloneSeed::Maximize) {
        return false;
      }
      setMaximized(true);
      m_alone.action = AloneAction::Maximize;
      return true;
    }
    if ((delta.defaultScrollingExtentPx || delta.defaultScrollingExtent)
        && m_workspace != nullptr
        && !scheduledFullscreen()
        && !m_maximizedToEdges
        && !scheduledMaximized()) {
      if (const std::optional<double> current = m_workspace->columnWidthFraction(*this)) {
        // Pixel rules take precedence over fraction rules
        if (delta.defaultScrollingExtentPx) {
          if (*delta.defaultScrollingExtentPx != *current) {
            m_alone.savedWidthFrac = current;
            m_workspace->setColumnExtent(*this, delta.defaultScrollingExtentPx, std::nullopt);
            m_alone.action = AloneAction::Width;
            return true;
          }
        } else if (delta.defaultScrollingExtent) {
          if (*delta.defaultScrollingExtent != *current) {
            m_alone.savedWidthFrac = current;
            m_workspace->setColumnExtent(*this, std::nullopt, delta.defaultScrollingExtent);
            m_alone.action = AloneAction::Width;
            return true;
          }
        }
        m_alone.savedWidthFrac = m_workspace->defaultColumnWidthFraction();
        m_alone.action = AloneAction::Width;
        return true;
      }
    }
    return false;
  }

  // Undoes the effect that was applied. For the width, the value saved before is restored, it is cleared even when
  // the window no longer has a column (the layout changed).
  void View::revertAloneRuleEffects() {
    switch (m_alone.action) {
    case AloneAction::Fullscreen:
      if (scheduledFullscreen()) {
        setFullscreen(false);
      }
      break;
    case AloneAction::MaximizeToEdges:
      if (m_maximizedToEdges) {
        setMaximizedToEdges(false);
      }
      break;
    case AloneAction::Maximize:
      if (scheduledMaximized() && !m_maximizedToEdges) {
        setMaximized(false);
      }
      break;
    case AloneAction::Width:
      if (m_workspace != nullptr) {
        if (m_workspace->columnWidthFraction(*this)) {
          const std::optional<double> notAloneWidth = resolveRulesWithAlone(false).defaultScrollingExtent;
          m_workspace->setColumnExtent(
              *this, std::nullopt,
              notAloneWidth.value_or(m_alone.savedWidthFrac.value_or(m_workspace->defaultColumnWidthFraction()))
          );
        }
        m_alone.savedWidthFrac.reset();
      }
      break;
    case AloneAction::None:
      break;
    }
    m_alone.action = AloneAction::None;
  }

  void View::releaseColumnWideAloneEffect() {
    if (!m_alone.active || m_workspace == nullptr) {
      return;
    }
    if (m_alone.action != AloneAction::Maximize && m_alone.action != AloneAction::Width) {
      return;
    }
    const int column = m_workspace->layout().columnOf(this);
    if (column < 0) {
      return;
    }
    const auto& views = m_workspace->layout().columns()[static_cast<size_t>(column)].views;
    if (views.size() <= 1) {
      return;
    }
    // toggleFloating unmaximizes, then re-maximizes the float; keep it owned for the alone pass.
    const bool maximizeAlreadyUndone =
        m_alone.action == AloneAction::Maximize && (!scheduledMaximized() || m_maximizedToEdges);
    if (!maximizeAlreadyUndone) {
      revertAloneRuleEffects();
      m_alone.active = false;
      m_alone.lastDelta = {};
    }
    // The column survives, so its peers can reapply their own effects.
    for (View* other : views) {
      if (other != this) {
        other->m_alone.lastDelta = {};
      }
    }
  }

  // Called by the workspace whenever the tiled columns change, or on a config reload. The dynamic rules come first, so
  // `match.is_only_window` lands with them. If the window leaves the only column, the applied effect is undone. While
  // alone, the settings are only re-applied when the effective ones changed; gaining or losing a peer in the column
  // changes them too, because fullscreen and maximize-to-edges stop being applicable.
  bool View::notifyAloneStateChanged() {
    if (!m_mapped || m_workspace == nullptr) {
      return false;
    }
    refreshStateRuleEffects();
    const bool alone = isAloneInLayout();
    const bool soleTiled = m_workspace->isOnlyTiledView(this);
    if (!alone) {
      if (!m_alone.active) {
        // The window may become alone again with the same rules, so the old answer must not suppress that pass.
        m_alone.lastDelta = ResolvedWindowRule{};
        return false;
      }
      revertAloneRuleEffects();
      m_alone.lastDelta = ResolvedWindowRule{};
      m_alone.active = false;
      m_workspace->ensureFocusedVisible();
      return true;
    }
    ResolvedWindowRule delta = aloneRuleDiff(resolvedRules(), resolveRulesWithAlone(false));
    // A column can hold several windows. Fullscreen and maximize-to-edges cover the output, so they still need the
    // window to be the only tile; maximize and the scrolling extent belong to the whole column and stay applicable.
    if (!soleTiled) {
      delta.defaultFullscreen.reset();
      delta.defaultMaximizeToEdges.reset();
    }
    if (delta == m_alone.lastDelta) {
      return false;
    }
    bool changed = false;
    if (m_alone.active) {
      revertAloneRuleEffects();
      changed = true;
    }
    const bool applied = applyAloneRuleEffects(delta);
    m_alone.lastDelta = std::move(delta);
    m_alone.active = applied;
    return changed || applied;
  }

  // The alone rules can name the column the window opens in, and the attach must know that name before it looks for
  // the column, so a peer opening through the same name finds this window.
  void View::registerOpeningAloneColumn() {
    if (m_workspace == nullptr || !m_tiled || m_workspace->layoutMode() == LayoutMode::Stacking) {
      return;
    }
    const ResolvedWindowRule alone = resolveRulesWithAlone(true);
    if (m_workspace->wouldBeAloneInLayout(
            this, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
        )) {
      m_namedScrollingColumnName = alone.defaultScrollingColumn;
      m_namedScrollingColumnOrder = alone.defaultScrollingColumnOrder;
    }
  }

  // The opening configure states a window that will be in the only tiled column from its alone rules, before the view
  // is in the layout. Now that it is, notifyAloneStateChanged hands that state to the alone effect, so leaving alone
  // undoes it again. The seed is single-use: a later pass must not take over a state the user or the client chose.
  void View::settleOpeningAloneState() {
    // Restored maximize only steals alone ownership when the compositor honors it. Otherwise the alone rule owns the
    // state like any other window, and the client's session flag is ignored.
    const bool maximizedSeed =
        m_alone.openingSeed == AloneSeed::MaximizeToEdges || m_alone.openingSeed == AloneSeed::Maximize;
    const bool clientRequested = m_alone.openingSeed == AloneSeed::Fullscreen
        ? requestedFullscreen()
        : maximizedSeed && requestedMaximized() && config().general.honorRestoredMaximize;
    const bool soleTiled = m_workspace != nullptr && m_workspace->isOnlyTiledView(this);
    if (clientRequested) {
      // The client has asked for the state itself since the opening configure, so it owns it.
      m_alone.openingSeed = AloneSeed::None;
    } else if (!isAloneInLayout()) {
      // Another column reached the workspace first, so nothing owns the seeded state: neither the client nor the
      // window's not-alone rules. The arrange the attach marked carries the tiled size.
      if (m_alone.openingSeed == AloneSeed::Fullscreen) {
        setFullscreen(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_alone.openingSeed == AloneSeed::MaximizeToEdges) {
        setMaximizedToEdges(false);
      } else if (m_alone.openingSeed == AloneSeed::Maximize) {
        setMaximized(false);
      }
    } else if (!soleTiled) {
      // Another window joined the column. The output-covering states no longer apply, while a maximized column and
      // its extent do.
      if (m_alone.openingSeed == AloneSeed::Fullscreen) {
        setFullscreen(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_alone.openingSeed == AloneSeed::MaximizeToEdges) {
        setMaximizedToEdges(false);
      }
    }
    notifyAloneStateChanged();
    m_alone.openingSeed = AloneSeed::None;
  }

  bool View::confinePointer() { return resolvedRules().confinePointer.value_or(false); }

  double View::touchpadScrollFactor() { return resolvedRules().touchpadScrollFactor.value_or(1.0); }

  bool View::allowsShortcutsInhibit() { return resolvedRules().allowShortcutsInhibit.value_or(true); }

  std::optional<bool> View::tearingRuleOverride() { return resolvedRules().allowTearing; }

  bool View::borderUnfocused() { return resolvedRules().borderUnfocused.value_or(config().effects.borderUnfocused); }

  void View::applyOpeningColumnExtent(const ResolvedWindowRule& rule) {
    if (!m_tiled || (!rule.defaultScrollingExtentPx && !rule.defaultScrollingExtent)) {
      return;
    }
    if (m_namedScrollingColumnName && m_displacedHome) {
      if (!m_displacedHome->ownsNamedScrollingColumnExtent) {
        return;
      }
      m_displacedHome->pendingNamedScrollingColumnExtentPx = rule.defaultScrollingExtentPx;
      m_displacedHome->pendingNamedScrollingColumnExtent = rule.defaultScrollingExtent;
    }
    if (m_workspace != nullptr && (!m_namedScrollingColumnName || m_ownsNamedScrollingColumnExtent)) {
      m_workspace->setColumnExtent(*this, rule.defaultScrollingExtentPx, rule.defaultScrollingExtent);
    }
  }

  void View::applyWindowRules() {
    if (!m_mapped) {
      return;
    }
    // Late app ID or title settlement may select opening rules, but identity hints changed after map must not select
    // new one-shot behavior. is_alone never selects opening settings: alone effects are applied and undone on every
    // change to the workspace's tiled set.
    const std::optional<OutputIdentity> openingOutput = ruleOutputIdentity();
    const ResolvedWindowRule rule = resolveWindowRules(
        config(),
        {.appId = m_opening.appId,
         .title = m_opening.title,
         .xdgTag = m_opening.xdgTag,
         .contentType = m_opening.contentType,
         .state = m_opening.state,
         .output = openingOutput ? &*openingOutput : nullptr,
         .initialTitle = initialTitle(),
         .sandboxEngine = m_sandboxEngine},
        m_services.session.state.uptimeMs()
    );
    // A late title must not apply placement rules to a tool still waiting for its owner.
    if (attached() || (xwayland() && wantsAttach())) {
      m_opening.rules = rule;
      m_opening.history.push_back(rule);
      applyDynamicRules();
      return;
    }
    ScratchpadManager& scratchpadManager = m_services.desktop.scratchpads;
    const bool wasInScratchpad = scratchpadManager.contains(this);
    const bool scratchpadChanged =
        unseenInitialRuleValue(rule.defaultScratchpad, m_opening.history, &ResolvedWindowRule::defaultScratchpad);
    const bool defaultFloatingChanged =
        unseenInitialRuleValue(rule.defaultFloating, m_opening.history, &ResolvedWindowRule::defaultFloating);
    const bool floatingWidthChanged = unseenInitialExtentValue(
        rule.defaultFloatingWidthPx, rule.defaultFloatingWidth, m_opening.history,
        &ResolvedWindowRule::defaultFloatingWidthPx, &ResolvedWindowRule::defaultFloatingWidth
    );
    const bool floatingHeightChanged = unseenInitialExtentValue(
        rule.defaultFloatingHeightPx, rule.defaultFloatingHeight, m_opening.history,
        &ResolvedWindowRule::defaultFloatingHeightPx, &ResolvedWindowRule::defaultFloatingHeight
    );
    const bool floatingPositionChanged =
        unseenInitialRuleValue(rule.defaultPosition, m_opening.history, &ResolvedWindowRule::defaultPosition);
    bool floatingGeometryAppliedOnTransition = false;
    const bool enteringFloatingByRule = !wasInScratchpad && defaultFloatingChanged && *rule.defaultFloating && m_tiled;
    const bool placementChanged =
        (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value())
        && std::ranges::none_of(m_opening.history, [&](const ResolvedWindowRule& previous) {
             return previous.defaultOutput == rule.defaultOutput && previous.defaultWorkspace == rule.defaultWorkspace;
           });

    const bool namedScrollingColumnTupleUnseen =
        rule.defaultScrollingColumn.has_value()
        && std::ranges::none_of(m_opening.history, [&](const ResolvedWindowRule& previous) {
             return previous.defaultScrollingColumn == rule.defaultScrollingColumn
                 && previous.defaultScrollingColumnOrder == rule.defaultScrollingColumnOrder;
           });
    const bool namedScrollingColumnNameChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn != m_namedScrollingColumnName;
    const bool namedScrollingColumnOrderChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn == m_namedScrollingColumnName;
    std::optional<Workspace::NamedScrollingColumnChange> namedScrollingColumnChange;
    if (namedScrollingColumnNameChanged) {
      namedScrollingColumnChange = Workspace::NamedScrollingColumnChange::Name;
    } else if (namedScrollingColumnOrderChanged) {
      namedScrollingColumnChange = Workspace::NamedScrollingColumnChange::Order;
    }
    if (namedScrollingColumnChange) {
      m_namedScrollingColumnName = rule.defaultScrollingColumn;
      m_namedScrollingColumnOrder = rule.defaultScrollingColumnOrder;
    }

    if (!wasInScratchpad && placementChanged && m_workspace != nullptr) {
      const bool wasActivated = m_activated;
      WorkspaceGroup* targetGroup =
          windowRuleWorkspaceGroup(m_services.desktop.workspaces, m_services.scene.outputs, rule, m_workspace->group());
      Workspace* target = windowRuleWorkspace(m_services.desktop.workspaces, targetGroup, rule);
      if (target != nullptr && target != m_workspace) {
        setWorkspace(target, false);
        if (m_workspace == target) {
          if (!enteringFloatingByRule) {
            target->layoutAttach(
                this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
            );
            if (m_tiled && scheduledMaximized() && !m_maximizedToEdges) {
              setMaximized(true);
            }
          }
          if (wasActivated) {
            m_services.focus.focusView(this);
          }
        }
      }
    }

    // Identity can arrive after map. Apply a newly selected one-shot value, but never replay a value already applied at
    // map over the user's later state.
    // Move first so a simultaneous floating-size rule resolves against the destination output.
    if (!wasInScratchpad && defaultFloatingChanged) {
      const bool wantFloat = *rule.defaultFloating;
      if (wantFloat && m_floatedByStackingLayout) {
        m_floatedByStackingLayout = false;
      }
      if (wantFloat != !m_tiled) {
        if (wantFloat) {
          if (floatingWidthChanged) {
            m_pendingFloating.widthPx = rule.defaultFloatingWidthPx;
            m_pendingFloating.width = rule.defaultFloatingWidth;
          }
          if (floatingHeightChanged) {
            m_pendingFloating.heightPx = rule.defaultFloatingHeightPx;
            m_pendingFloating.height = rule.defaultFloatingHeight;
          }
          if (floatingPositionChanged) {
            m_pendingFloating.position = rule.defaultPosition;
          }
        }
        setFloating(wantFloat);
        floatingGeometryAppliedOnTransition = wantFloat && !m_tiled;
      }
    }

    if (namedScrollingColumnChange && m_workspace != nullptr) {
      m_workspace->applyNamedScrollingColumnRule(
          this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, *namedScrollingColumnChange
      );
    }

    std::optional<std::string_view> scratchpadTarget;
    if ((!wasInScratchpad || scratchpadChanged)
        && rule.defaultScratchpad
        && scratchpadManager.hasScratchpad(*rule.defaultScratchpad)) {
      scratchpadTarget = *rule.defaultScratchpad;
    } else if (wasInScratchpad) {
      scratchpadTarget = scratchpadManager.nameFor(this);
    }
    const bool updateScratchpad =
        scratchpadTarget && (scratchpadChanged || (wasInScratchpad && (placementChanged || defaultFloatingChanged)));

    const bool enteringScratchpad = scratchpadTarget && scratchpadManager.nameFor(this) != *scratchpadTarget;
    bool assignedScratchpad = false;
    if (updateScratchpad) {
      DesktopOutput* savedOutput = wasInScratchpad ? scratchpadManager.restoreOutputFor(this) : nullptr;
      Workspace* targetWorkspace = !wasInScratchpad ? m_workspace : nullptr;
      DesktopOutput* targetOutput = targetWorkspace != nullptr && targetWorkspace->group() != nullptr
          ? targetWorkspace->group()->output()
          : savedOutput;
      if (placementChanged) {
        WorkspaceGroup* fallbackGroup =
            targetOutput != nullptr ? m_services.desktop.workspaces.groupOn(targetOutput) : nullptr;
        WorkspaceGroup* targetGroup =
            windowRuleWorkspaceGroup(m_services.desktop.workspaces, m_services.scene.outputs, rule, fallbackGroup);
        targetWorkspace = windowRuleWorkspace(m_services.desktop.workspaces, targetGroup, rule);
        targetOutput = targetGroup != nullptr ? targetGroup->output() : targetOutput;
      }
      if (targetOutput == nullptr) {
        targetOutput = currentOutput();
      }
      std::optional<bool> restoreTiled;
      if (!wasInScratchpad) {
        restoreTiled = m_pinned ? m_restoreTiledAfterUnpin : m_tiled;
      }
      if (defaultFloatingChanged) {
        restoreTiled = !*rule.defaultFloating;
      }
      if (targetOutput != nullptr) {
        const bool wasActivated = m_activated;
        assignedScratchpad = scratchpadManager.assignAutomatic(
            this, *scratchpadTarget, targetOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = targetOutput,
                .restoreWorkspace = targetWorkspace,
                .focusOrigin = currentOutput(),
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = !wasInScratchpad || placementChanged,
            }
        );
        if (assignedScratchpad
            && scratchpadChanged
            && rule.defaultFocused.value_or(false)
            && scratchpadManager.summon(*scratchpadTarget, targetOutput, this)
            && wasActivated) {
          m_services.focus.focusView(this);
        }
      }
    }
    const bool inScratchpad = wasInScratchpad || assignedScratchpad;
    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultPinned, m_opening.history, &ResolvedWindowRule::defaultPinned)) {
      setPinned(*rule.defaultPinned, false);
    }

    const bool defaultExtentChanged = unseenInitialExtentValue(
        rule.defaultScrollingExtentPx, rule.defaultScrollingExtent, m_opening.history,
        &ResolvedWindowRule::defaultScrollingExtentPx, &ResolvedWindowRule::defaultScrollingExtent
    );
    // A late scratchpad rule can create a new column even when the extent was already applied on the workspace.
    if (defaultExtentChanged || (assignedScratchpad && enteringScratchpad)) {
      applyOpeningColumnExtent(rule);
    }
    if (defaultExtentChanged && !m_tiled) {
      m_savedScrollingExtent = {.px = rule.defaultScrollingExtentPx, .fraction = rule.defaultScrollingExtent};
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && (floatingWidthChanged || floatingHeightChanged)) {
      if (!m_tiled) {
        const wlr_box usable = floatingUsableArea();
        const auto size = floatingRuleSize(rule, usable);
        auto [width, height] = floatingSize();
        if (floatingWidthChanged && size[0] > 0) {
          width = size[0];
        }
        if (floatingHeightChanged && size[1] > 0) {
          height = size[1];
        }
        if (width > 0 && height > 0) {
          resetResizePhysics();
          requestFloatingSize(width, height);
          if (m_floating.restoredOrigin(usable)) {
            clampFloatingPositionForSize(width, height);
            rememberFloatingPosition();
          } else {
            placeInUsableArea(std::nullopt, std::array{width, height});
          }
        }
      } else {
        if (floatingWidthChanged) {
          m_pendingFloating.widthPx = rule.defaultFloatingWidthPx;
          m_pendingFloating.width = rule.defaultFloatingWidth;
        }
        if (floatingHeightChanged) {
          m_pendingFloating.heightPx = rule.defaultFloatingHeightPx;
          m_pendingFloating.height = rule.defaultFloatingHeight;
        }
      }
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && floatingPositionChanged) {
      if (!m_tiled) {
        resetResizePhysics();
        placeInUsableArea(rule.defaultPosition);
      } else {
        m_pendingFloating.position = rule.defaultPosition;
      }
    }

    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultFullscreen, m_opening.history, &ResolvedWindowRule::defaultFullscreen)
        && *rule.defaultFullscreen
        && !scheduledFullscreen()) {
      setFullscreen(true);
    }

    if (!inScratchpad
        && unseenInitialRuleValue(
            rule.defaultMaximizeToEdges, m_opening.history, &ResolvedWindowRule::defaultMaximizeToEdges
        )
        && *rule.defaultMaximizeToEdges
        && !m_maximizedToEdges) {
      setMaximizedToEdges(true);
    }

    if (!inScratchpad
        && !openingParented()
        && unseenInitialRuleValue(rule.defaultMaximize, m_opening.history, &ResolvedWindowRule::defaultMaximize)
        && *rule.defaultMaximize
        && !scheduledMaximized()) {
      setMaximized(true);
    }

    // A later initial identity signal compares against every resolution already considered, so it cannot replay an
    // earlier one-shot value over intervening user state. Keep the latest resolution for later parent changes.
    m_opening.rules = rule;
    m_opening.history.push_back(rule);

    // Dynamic effects use the current identity hints, including ones changed after map.
    applyDynamicRules();
  }

  void View::refreshStartupRuleEffects() {
    m_rulesGeneration = 0;
    if (m_mapped) {
      applyDynamicRules();
    }
  }

  void View::refreshStateRuleEffects(bool present) {
    // Workspace privacy can change even when every window-rule selector stays the same.
    refreshCaptureProtection();
    syncMinimizeEligibility();
    if (m_mapped && (m_appliedRuleState != ruleState() || m_appliedRuleOutput != currentOutput())) {
      applyDynamicRules(nullptr, present);
    }
    // Attached dialogs have no layout membership of their own. Their workspace follows this view, including
    // same-output moves that change neither output nor focus, so refresh their cached rules with the parent.
    for (View* attachment : m_attachments) {
      attachment->refreshStateRuleEffects();
    }
  }

  WindowRuleState View::ruleState() const {
    const Workspace* ruleWorkspace = workspace();
    return {
        .focused = m_borderFocusedState,
        .floating = !m_tiled,
        .fullscreen = scheduledFullscreen(),
        .maximized = scheduledMaximized(),
        .maximizedToEdges = m_maximizedToEdges,
        .pinned = m_pinned,
        .scratchpad = m_inScratchpad,
        .alone = isAloneInLayout(),
        .onlyWindow = isOnlyWindowOnWorkspace(),
        .dialog = shellParent() != nullptr,
        .castTarget = m_services.captures.captures(*this),
        .layout = m_workspace != nullptr ? std::optional{m_workspace->layoutMode()} : std::nullopt,
        .workspaceName = ruleWorkspace != nullptr && !ruleWorkspace->scratchpad() && ruleWorkspace->named()
            ? std::optional{ruleWorkspace->name()}
            : std::nullopt,
        .workspaceIndex = ruleWorkspace != nullptr && !ruleWorkspace->scratchpad() && ruleWorkspace->attached()
            ? std::optional{ruleWorkspace->index() + 1}
            : std::nullopt,
    };
  }

  const ResolvedWindowRule& View::resolvedRules() {
    const std::optional<std::string_view> ruleAppId = ruleText(appId());
    const std::optional<std::string_view> ruleTitle = ruleText(title());
    const std::optional<std::string_view> ruleInitialTitle = initialTitle();
    const uint64_t generation = configStore().generation();
    DesktopOutput* ruleOutput = currentOutput();
    const WindowRuleState state = ruleState();

    // An unset identity string is a distinct key from an empty one: only the latter matches a pattern accepting the
    // empty string, so a client that replaces a missing title with an empty one must re-resolve.
    if (m_rulesGeneration == generation
        && m_rulesState == state
        && m_rulesOutput == ruleOutput
        && m_rulesAppId == ruleAppId
        && m_rulesTitle == ruleTitle
        && m_rulesInitialTitle == ruleInitialTitle
        && m_rulesXdgTag == m_xdgTag
        && m_rulesContentType == m_contentType) {
      return m_rules;
    }

    const std::optional<OutputIdentity> outputIdentity = ruleOutputIdentity(ruleOutput);
    m_rules = resolveWindowRules(
        config(),
        {.appId = ruleAppId,
         .title = ruleTitle,
         .xdgTag = m_xdgTag,
         .contentType = m_contentType,
         .state = state,
         .output = outputIdentity ? &*outputIdentity : nullptr,
         .initialTitle = ruleInitialTitle,
         .sandboxEngine = m_sandboxEngine},
        m_services.session.state.uptimeMs()
    );
    m_rulesGeneration = generation;
    m_rulesState = state;
    m_rulesOutput = ruleOutput;
    m_rulesAppId = ruleAppId;
    m_rulesTitle = ruleTitle;
    m_rulesInitialTitle = ruleInitialTitle;
    m_rulesXdgTag = m_xdgTag;
    m_rulesContentType = m_contentType;
    return m_rules;
  }

  AnimationConfig::WindowsIn View::windowsInAnimation() {
    auto open = config().animation.windowsIn;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationWindowsInEnabled) {
      open.enabled = *rules.animationWindowsInEnabled;
    }
    if (rules.animationWindowsInDurationMs) {
      open.durationMs = *rules.animationWindowsInDurationMs;
    }
    if (rules.animationWindowsInCurve) {
      open.curve = *rules.animationWindowsInCurve;
    }
    if (rules.animationWindowsInStyle) {
      open.style = *rules.animationWindowsInStyle;
    }
    if (rules.animationWindowsInScale) {
      open.scale = *rules.animationWindowsInScale;
    }
    return open;
  }

  std::optional<CloseSnapshotOverrides> View::windowsOutAnimation() {
    const auto& animation = config().animation;
    const auto& close = animation.windowsOut;
    const ResolvedWindowRule& rules = resolvedRules();
    if (!animation.enabled || !rules.animationWindowsOutEnabled.value_or(close.enabled)) {
      return std::nullopt;
    }
    // Both live windows and overview cards leave a snapshot that can outlive the view and its resolved rules.
    return CloseSnapshotOverrides{
        .durationMs = rules.animationWindowsOutDurationMs.value_or(close.durationMs),
        .curve = rules.animationWindowsOutCurve.value_or(close.curve),
        .style = rules.animationWindowsOutStyle.value_or(close.style),
        .scale = rules.animationWindowsOutScale.value_or(close.scale),
        .effect = rules.animationWindowsOutEffect,
    };
  }

  AnimationConfig::WindowsMove View::windowsMoveAnimation() {
    auto move = config().animation.windowsMove;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationWindowsMoveEnabled) {
      move.enabled = *rules.animationWindowsMoveEnabled;
    }
    if (rules.animationWindowsMoveDurationMs) {
      move.durationMs = *rules.animationWindowsMoveDurationMs;
    }
    if (rules.animationWindowsMoveCurve) {
      move.curve = *rules.animationWindowsMoveCurve;
    }
    return move;
  }

  AnimationConfig::WindowsResize View::windowsResizeAnimation() {
    auto resize = config().animation.windowsResize;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationWindowsResizeEnabled) {
      resize.enabled = *rules.animationWindowsResizeEnabled;
    }
    if (rules.animationWindowsResizeDurationMs) {
      resize.durationMs = *rules.animationWindowsResizeDurationMs;
    }
    if (rules.animationWindowsResizeCurve) {
      resize.curve = *rules.animationWindowsResizeCurve;
    }
    return resize;
  }

  AnimationConfig::WindowsOpacity View::windowsOpacityAnimation() {
    auto opacity = config().animation.windowsOpacity;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationWindowsOpacityEnabled) {
      opacity.enabled = *rules.animationWindowsOpacityEnabled;
    }
    if (rules.animationWindowsOpacityDurationMs) {
      opacity.durationMs = *rules.animationWindowsOpacityDurationMs;
    }
    if (rules.animationWindowsOpacityCurve) {
      opacity.curve = *rules.animationWindowsOpacityCurve;
    }
    return opacity;
  }

  AnimationConfig::Border View::borderAnimation() {
    auto border = config().animation.border;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationBorderEnabled) {
      border.enabled = *rules.animationBorderEnabled;
    }
    if (rules.animationBorderDurationMs) {
      border.durationMs = *rules.animationBorderDurationMs;
    }
    if (rules.animationBorderCurve) {
      border.curve = *rules.animationBorderCurve;
    }
    return border;
  }

  AnimationConfig::DimUnfocused View::dimUnfocusedAnimation() {
    auto dim = config().animation.dimUnfocused;
    const ResolvedWindowRule& rules = resolvedRules();
    if (rules.animationDimUnfocusedEnabled) {
      dim.enabled = *rules.animationDimUnfocusedEnabled;
    }
    if (rules.animationDimUnfocusedDurationMs) {
      dim.durationMs = *rules.animationDimUnfocusedDurationMs;
    }
    if (rules.animationDimUnfocusedCurve) {
      dim.curve = *rules.animationDimUnfocusedCurve;
    }
    if (rules.animationDimUnfocusedDim) {
      dim.dim = *rules.animationDimUnfocusedDim;
    }
    return dim;
  }

  const std::string* View::animationEffectOverride(AnimationEvent event) {
    // A rule that matches on focus state resolves again as the focus moves, so read the resolution itself.
    // Pinned by rule_enabled_dim_effect.
    const ResolvedWindowRule& rules = resolvedRules();
    switch (event) {
    case AnimationEvent::WindowsIn:
      return rules.animationWindowsInEffect ? &*rules.animationWindowsInEffect : nullptr;
    case AnimationEvent::WindowsMove:
      return rules.animationWindowsMoveEffect ? &*rules.animationWindowsMoveEffect : nullptr;
    case AnimationEvent::Border:
      return rules.animationBorderEffect ? &*rules.animationBorderEffect : nullptr;
    case AnimationEvent::DimUnfocused:
      return rules.animationDimUnfocusedEffect ? &*rules.animationDimUnfocusedEffect : nullptr;
    default:
      return nullptr;
    }
  }

  void View::refreshEffectSelection() {
    applyDynamicRules();
    scheduleFrame();
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::onEffectSelectionIdle(void* data) {
    auto* view = static_cast<View*>(data);
    view->m_effectSelectionIdle = nullptr;
    if (view->m_mapped) {
      view->refreshEffectSelection();
    }
  }

  void View::applyDynamicRules(const ResolvedWindowRule* resolved, bool present) {
    const bool frame = m_services.scene.effects.buildingFrame();
    if (!frame && m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
    const ResolvedWindowRule& rule = resolved != nullptr ? *resolved : resolvedRules();
    const bool focusChanged = m_appliedRuleState.focused != ruleState().focused;
    m_appliedRuleState = ruleState();
    m_appliedRuleOutput = currentOutput();
    if (const bool allowed = rule.allowShortcutsInhibit.value_or(true); allowed != m_allowShortcutsInhibit) {
      m_allowShortcutsInhibit = allowed;
      m_services.hooks.shortcutsInhibitChanged();
    }
    const std::optional<TitleBarMode> titleBarMode = rule.titleBar;
    if (m_titleBarMode != titleBarMode) {
      m_titleBarMode = titleBarMode;
      refreshTitleBar();
    }
    syncXdgDecorationMode(titleBarMode.value_or(config().appearance.titleBar.mode));
    if (m_titleBarButtons != rule.titleBarButtons) {
      m_titleBarButtons = rule.titleBarButtons;
      syncTitleBarButtons();
    }
    const AppearanceConfig::TitleBar titleBarStyle = resolveTitleBarStyle(config().appearance.titleBar, rule);
    if (m_titleBarStyle != titleBarStyle) {
      const bool heightChanged = m_titleBarStyle.height != titleBarStyle.height;
      m_titleBarStyle = titleBarStyle;
      syncTitleBarStyle();
      if (heightChanged) {
        refreshTitleBar();
      }
    }
    const ColorsConfig::TitleBar titleBarColors = resolveTitleBarColors(config().colors.titleBar, rule);
    if (m_titleBarColors != titleBarColors) {
      m_titleBarColors = titleBarColors;
      syncTitleBarColors();
    }
    const auto resolve = [&](EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected) {
      EffectSlot& slot = m_effects.slot(kind);
      const std::string& selector = selected ? *selected : fallback;
      const auto source = selected ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
      if (frame) {
        if (slot.configuredSelector == selector && slot.configuredSource == source) {
          return;
        }
        if ((!selector.empty() && selector != kEffectOff) || !slot.name.empty() || !slot.pool.empty()) {
          if (m_effectSelectionIdle == nullptr) {
            m_effectSelectionIdle = wl_event_loop_add_idle(m_services.protocols.loop, onEffectSelectionIdle, this);
            if (m_effectSelectionIdle == nullptr) {
              kLog.error("failed to defer effect selection after a frame-time rule change");
            }
          }
          return;
        }
        // Empty/off selectors need no allocation policy or idle source.
      }
      const auto before = std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed);
      slot.configuredSelector = selector;
      slot.configuredSource = source;
      if (!frame) {
        m_services.hooks.resolveEffect(slot, kind, m_mapped);
      }
      if (m_mapped && before != std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed)) {
        scheduleFrame();
        m_services.session.events.changed(StateEvent::Windows);
      }
    };
    resolve(EffectKind::Border, config().effects.border, rule.borderEffect);
    resolve(EffectKind::Window, config().effects.window, rule.windowEffect);
    resolve(EffectKind::Backdrop, config().effects.backdrop, rule.backdropEffect);
    const bool hadBackdrop = !m_effects.backdropName().empty();
    const bool backdropChanged = m_effects.backdropName() != m_effects.slot(EffectKind::Backdrop).effectiveName();
    m_effects.syncNames(config().effects);
    // Tile spacing stays on the global border width, so a decoration change redraws this window without an arrange.
    const bool ringChanged = m_decoration.applyRule(rule, m_effects.backdropName());
    const bool paddingChanged = m_decoration.setBorderPadding(m_effects.borderPadding());
    if (ringChanged || paddingChanged) {
      updateBorderGeometry();
      applyCornerRadius();
      updateShadow();
    }
    if (paddingChanged || backdropChanged) {
      // Overview cards lay out their rings from the padding and their blur node from the backdrop.
      if (Overview& overview = m_services.desktop.overview; overview.active()) {
        overview.onViewPresentationChanged(this);
        scheduleFrame();
      }
    }
    const auto& opacityAnimation = windowsOpacityAnimation();
    const bool animateFocus = m_mapped && config().animation.enabled && opacityAnimation.enabled;
    const auto now = static_cast<double>(m_services.scene.clock.nowMsec());
    const auto update = [&](AnimatedValue& value, double target) {
      if (animateFocus && focusChanged && value.target() != target) {
        value.tick(now);
        value.retarget(target, opacityAnimation.durationMs, opacityAnimation.curve);
        value.tick(now);
        scheduleFrame();
      } else if (!animateFocus || value.target() != target) {
        value.snap(target);
      }
    };
    const double targetOpacity = m_opacityOverride.value_or(rule.opacity.value_or(1.0));
    update(m_ruleOpacity, targetOpacity);
    update(m_ruleBlur, rule.blur.value_or(false) ? 1.0 : 0.0);
    updateBorderColor(focusChanged);
    // A rule selected by state or title can change the dim amount without a focus change.
    retargetFocusShade(false);
    setFadeAlpha(m_fadeAlpha);
    m_ruleCaptureBlocked = rule.blockCapture.value_or(false);
    refreshCaptureProtection();
    if (const bool backgroundRender = rule.backgroundRender.value_or(false); backgroundRender != m_backgroundRender) {
      m_backgroundRender = backgroundRender;
      m_services.frames.scheduleSuspensionSync();
    }
    m_presentation.setFullscreenOpaque(fullscreenOpaque());
    updateDimBehind();
    updateBlur();
    if (hadBackdrop || !m_effects.backdropName().empty()) {
      forEachPopupSurface(
          [](wlr_surface* surface, int, int, void*) {
            if (Popup* popup = Popup::fromSurface(surface)) {
              popup->updateBlur();
            }
          },
          nullptr
      );
    }
    // updateBlur creates the full node box. Re-apply the owning output's clip immediately, because focus, title, and
    // app-id rule refreshes do not necessarily produce a later surface commit or layout pass.
    if (present && m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
    }
    if (m_mapped) {
      // Static effects and frozen clocks may never trigger another animation tick.
      syncAnimationEffects();
      m_services.scene.outputs.presentationChanged();
    }
  }
} // namespace umbriel
