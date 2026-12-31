#include "view/opening_rules.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/foreign_toplevel.h"
#include "view/rule_destination.h"
#include "view/scratchpad_inheritance.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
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

    ScratchpadManager::AutomaticAdmission padAdmission(const View& view, bool restoreTiled) {
      Workspace* workspace = view.ownWorkspace();
      DesktopOutput* output =
          workspace != nullptr && workspace->group() != nullptr ? workspace->group()->output() : view.currentOutput();
      return {
          .restoreOutput = output,
          .restoreWorkspace = workspace,
          .focusOrigin = output,
          .restoreTiled = restoreTiled,
          .updateRestoreLocation = true,
      };
    }
  } // namespace

  OpeningRules::OpeningRules(
      View& view, const OpeningDestinations& destinations, const SessionState& session, const Overview& overview,
      FocusManager& focus, const std::function<bool(const wlr_xdg_toplevel*)>& dragCarries
  )
      : m_view(view), m_outputs(destinations.outputs), m_session(session), m_workspaces(destinations.workspaces),
        m_scratchpads(destinations.scratchpads), m_displacement(destinations.displacement), m_overview(overview),
        m_focus(focus), m_dragCarries(dragCarries) {}

  void OpeningRules::claimInheritedScratchpad(const WindowRuleState& state) {
    OpeningPlacement& opening = m_view.opening();
    const ShellRole& role = m_view.role();
    if (opening.pending()
        || (role.xwayland() == nullptr && m_view.everMapped())
        || m_view.fullscreen().requestedOutput() != nullptr
        || opening.parented()
        || role.passiveUtility()
        || m_dragCarries(role.toplevel())) {
      return;
    }
    const View* source = m_focus.scratchpadWindow();
    if (source == nullptr) {
      return;
    }
    const ShellRole& peer = source->role();
    if (!sameScratchpadApplication(
            {role.pid(), role.appId(), role.xwayland() != nullptr},
            {peer.pid(), peer.appId(), peer.xwayland() != nullptr}
        )) {
      return;
    }
    const DesktopOutput* output = m_scratchpads.outputFor(source);
    const auto& pads = m_scratchpads.pads();
    const std::string_view name = pads.launchDestination(pads.activeOn(output));
    if (name.empty() || name != m_scratchpads.nameFor(source)) {
      return;
    }

    // Keyboard focus may be on a different output from the pointer. Match and restore under the pad.
    const WorkspaceGroup* group = m_workspaces.groupOn(output);
    if (group != nullptr
        && group->active() != nullptr
        && allowsScratchpadInheritance(m_view.rules().resolve(state, output))) {
      opening.inheritScratchpad(*group->active(), name);
    }
  }

  void OpeningRules::windowUnmapped() {
    m_columnName.reset();
    m_columnOrder.reset();
  }

  void OpeningRules::applyColumnExtent(const ResolvedWindowRule& rule) {
    if (!m_view.placement().tiled() || (!rule.defaultScrollingExtentPx && !rule.defaultScrollingExtent)) {
      return;
    }
    if (const DisplacedHome* home = m_columnName ? m_displacement.homeOf(m_view) : nullptr) {
      if (!home->ownsNamedScrollingColumnExtent) {
        return;
      }
      m_displacement.columnExtentRuled(m_view, rule.defaultScrollingExtentPx, rule.defaultScrollingExtent);
    }
    if (m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->extents().speaksFor(&m_view)) {
      m_view.ownWorkspace()->applyTileExtent(m_view, rule.defaultScrollingExtentPx, rule.defaultScrollingExtent);
    }
  }

  bool OpeningRules::inheritScratchpad(bool restoreTiled) {
    if (!m_view.mapped()
        || m_scratchpads.contains(&m_view)
        || m_view.rules().opening().rules.defaultScratchpad
        || m_view.rules().opening().rules.defaultWorkspace
        || m_view.rules().opening().rules.defaultPinned.value_or(false)) {
      return false;
    }
    View* parent = m_view.attachment().shellParent();
    if (parent == nullptr) {
      return false;
    }
    ScratchpadManager::AutomaticAdmission admission = padAdmission(m_view, restoreTiled);
    admission.focusOrigin = m_scratchpads.outputFor(parent);
    return m_scratchpads.assignFromParent(&m_view, parent, admission);
  }

  void OpeningRules::admitToWorkspace(const ResolvedWindowRule& rule, bool launchRuleOverride) {
    Workspace* launchWorkspace = m_view.opening().launchWorkspace();
    if (!launchRuleOverride && m_view.ownWorkspace() == nullptr && launchWorkspace != nullptr) {
      m_view.setWorkspace(launchWorkspace, false, LayoutAttachOrigin::OpeningView);
    } else if (launchRuleOverride && m_view.ownWorkspace() != nullptr) {
      m_view.setWorkspace(nullptr, false);
    }
    if (m_view.ownWorkspace() != nullptr) {
      if (!rule.defaultScratchpad) {
        m_view.alone().registerOpeningColumn();
      }
      m_view.ownWorkspace()->layoutAttach(
          &m_view, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
      );
    } else if (!m_view.opening().attach(rule, LayoutAttachOrigin::OpeningView)) {
      m_view.setOnActiveWorkspace(true);
    }
  }

  void OpeningRules::admitToScratchpad(Pass& pass) {
    const ResolvedWindowRule& rule = pass.rule;
    if (rule.defaultScratchpad && m_scratchpads.pads().find(*rule.defaultScratchpad) != nullptr) {
      const ScratchpadManager::AutomaticAdmission admission = padAdmission(m_view, pass.restoreTiled);
      pass.inScratchpad =
          m_scratchpads.assignAutomatic(&m_view, *rule.defaultScratchpad, admission.restoreOutput, admission);
      if (pass.inScratchpad && rule.defaultFocused.value_or(false)) {
        m_scratchpads.summon(*rule.defaultScratchpad, admission.restoreOutput, &m_view);
      }
    }
    if (!pass.inScratchpad) {
      pass.inScratchpad = inheritScratchpad(pass.restoreTiled);
    }
    const OpeningPlacement& launch = m_view.opening();
    if (!pass.inScratchpad
        && launch.pending()
        && !pass.launchRuleOverride
        && !launch.scratchpad().empty()
        && !rule.defaultPinned.value_or(false)) {
      const ScratchpadManager::AutomaticAdmission admission = padAdmission(m_view, pass.restoreTiled);
      pass.inLaunchScratchpad =
          m_scratchpads.assignAutomatic(&m_view, launch.scratchpad(), admission.restoreOutput, admission);
      pass.inheritedScratchpad = pass.inLaunchScratchpad && launch.fromFocusedApp();
      if (pass.inLaunchScratchpad
          && !pass.inheritedScratchpad
          && m_scratchpads.pads().activeOn(admission.restoreOutput) == launch.scratchpad()) {
        m_scratchpads.summon(launch.scratchpad(), admission.restoreOutput, &m_view);
      }
      pass.inScratchpad = pass.inLaunchScratchpad;
    }
  }

  std::optional<std::array<int, 2>>
  OpeningRules::sizeFloat(const ResolvedWindowRule& rule, const std::array<int, 2>& configured) {
    // The title can select a different rule after the opening configure but before the first buffer maps.
    // Preserve the client's committed size on axes whose rule dimensions were already configured.
    const auto size = m_view.floatingSize().ruleSize(rule, m_view.floatingGeometry().usableArea());
    const bool resizeWidth = size[0] > 0 && size[0] != configured[0];
    const bool resizeHeight = size[1] > 0 && size[1] != configured[1];
    if (!resizeWidth && !resizeHeight) {
      return std::nullopt;
    }
    const wlr_box geometry = m_view.role().geometry();
    const std::array<int, 2> requested{
        resizeWidth ? size[0] : geometry.width, resizeHeight ? size[1] : geometry.height
    };
    m_view.floatingSize().request(requested[0], requested[1]);
    return requested;
  }

  bool OpeningRules::settleLaunch(const Pass& pass) {
    OpeningPlacement& launch = m_view.opening();
    if (!launch.pending()) {
      return false;
    }
    Workspace* workspace = m_view.ownWorkspace();
    const bool used = !pass.launchRuleOverride
        && (pass.inLaunchScratchpad
            || (!pass.inScratchpad && workspace != nullptr && workspace == launch.launchWorkspace()));
    bool silent = false;
    if (pass.inheritedScratchpad) {
      // The seat can leave a visible pad while it still remembers its last focused member.
      const View* focused = m_focus.scratchpadWindow();
      silent = focused == nullptr || m_scratchpads.nameFor(focused) != launch.scratchpad();
    } else if (used) {
      DesktopOutput* preferredOutput = m_outputs.preferred();
      const WorkspaceGroup* preferredGroup =
          preferredOutput != nullptr ? m_workspaces.groupOn(preferredOutput) : nullptr;
      silent = pass.inLaunchScratchpad ? m_scratchpads.pads().activeOn(preferredOutput) != launch.scratchpad()
                                       : workspace != (preferredGroup != nullptr ? preferredGroup->active() : nullptr);
    }
    launch.clear(!used || pass.inLaunchScratchpad, !used);
    return silent;
  }

  void OpeningRules::focusOpening(Pass& pass, bool launchSilent) {
    const ResolvedWindowRule& rule = pass.rule;
    Workspace* workspace = m_view.ownWorkspace();
    const std::optional<bool> deferredActivation = m_view.opening().takeDeferredActivation();
    const bool activateOnMap = deferredActivation.has_value()
        && rule.focusOnActivate.value_or(*deferredActivation || config().general.focusOnActivate);
    // An independent float must not cover fullscreen merely by opening. Explicit focus rules and activation can
    // reveal it, while dialogs retain their normal parent-aware opening behavior.
    const View* previousFocus = workspace != nullptr ? workspace->focusedView() : nullptr;
    const bool protectsFullscreen = !pass.inScratchpad
        && !m_view.placement().ownPinned()
        && !m_view.placement().tiled()
        && !m_view.opening().parented()
        && !m_view.role().requestedFullscreen()
        && !m_view.role().scheduledFullscreen()
        && !rule.defaultFullscreen.value_or(false)
        && workspace != nullptr
        && ((previousFocus != nullptr && previousFocus->role().scheduledFullscreen())
            || workspace->floating().layerRaised());
    pass.focus = !pass.utility
        && (activateOnMap
            || (!deferredActivation.value_or(false) && rule.defaultFocused.value_or(!protectsFullscreen)));
    // In single-window mode a background peer must not replace the window that keeps focus.
    if (pass.inheritedScratchpad
        && !launchSilent
        && !m_view.ownWorkspaceShown()
        && pass.focus
        && !m_session.hidden()
        && m_view.role().acceptsKeyboardFocus()) {
      m_scratchpads.summon(m_scratchpads.nameFor(&m_view), m_scratchpads.outputFor(&m_view), &m_view);
    }
    const bool hiddenScratchpad = pass.inScratchpad && !m_view.ownWorkspaceShown();
    if (!m_session.hidden() && pass.focus && !hiddenScratchpad && !launchSilent) {
      if (m_view.placement().tiled() && workspace != nullptr) {
        workspace->deferFocusChrome();
      }
      m_focus.focusView(&m_view, activateOnMap ? FocusReason::XdgActivation : FocusReason::Startup);
      pass.warpPointer = config().input.cursor.warpOnOpen && !m_overview.active();
    } else if (deferredActivation.has_value() || m_view.role().wantsAttention()) {
      m_view.activation().setUrgent(true);
    }
  }

  void OpeningRules::applyStates(const Pass& pass) {
    const ResolvedWindowRule& rule = pass.rule;
    if (!pass.inScratchpad) {
      // Opening state is compositor-owned. Clients may restore a saved maximized
      // flag during this transition; only an explicit window rule or an honored
      // restore overrides the layout's initial size. Tiled and stacking restores
      // follow client_maximize; a tile's rule-owned full-width column stays below the edges.
      const Workspace* workspace = m_view.ownWorkspace();
      const bool ruleMaximized = !m_view.opening().parented() && rule.defaultMaximize.value_or(false);
      const bool restoredMaximized = config().general.honorRestoredMaximize && m_view.role().requestedMaximized();
      const bool restoreToEdges = restoredMaximized
          && workspace != nullptr
          && (m_view.placement().tiled() || workspace->layoutMode() == LayoutMode::Stacking)
          && workspace->layoutConfig().clientMaximize == ClientMaximize::Edges;
      if (ruleMaximized || (restoredMaximized && !restoreToEdges)) {
        m_view.maximize().set(true);
      }
      // `focus` is the reveal argument here and below: the strip follows focus, so an opener that does not take
      // focus must not scroll it away from the window that still holds focus.
      if (restoreToEdges) {
        m_view.maximize().setToEdges(true, true, pass.focus);
      }
    }
    // After default_maximize so maximize-to-edges wins the column, but before
    // fullscreen: fullscreen leaves and restores the maximize-to-edges state.
    // These two also present a window that opens into a scratchpad.
    if (rule.defaultMaximizeToEdges.value_or(false)) {
      m_view.maximize().setToEdges(true, true, pass.focus);
    }
    // Fullscreen after workspace + focus so the view lands in the right place.
    if (rule.defaultFullscreen.value_or(false)) {
      m_view.fullscreen().set(true, FullscreenExitLayout::Immediate, pass.focus);
    }
    m_view.alone().settleOpening();
  }

  OpeningRules::Admission OpeningRules::admit(bool utility, const std::array<int, 2>& configuredSize) {
    // Resolve opening rules before startup focus and placement can change
    // state-based matches. Dynamic rules use the live state later.
    OpeningPlacement& opening = m_view.opening();
    WindowPlacement& placement = m_view.placement();
    placement.setOpening(opening.looksTiled());
    WindowRuleState state = m_view.rules().state();
    state.focused = false;
    state.alone = false;
    Pass pass{.rule = opening.resolveRules(state), .utility = utility};
    ResolvedWindowRule& rule = pass.rule;
    // spawn-floating acts as a default_floating rule; an explicit default_floating rule decides instead.
    if (opening.floating() && !rule.defaultFloating) {
      rule.defaultFloating = true;
    }
    m_view.rules().beginOpening(rule, state);
    setColumn(rule.defaultScrollingColumn, rule.defaultScrollingColumnOrder);
    m_columnDisplay = rule.defaultColumnDisplay;
    pass.launchRuleOverride = opening.overriddenBy(rule);
    if (rule.defaultFloating) {
      placement.setOpening(!*rule.defaultFloating);
    }
    pass.restoreTiled = placement.tiled();
    pass.dragged = m_dragCarries(m_view.role().toplevel());
    // App-wide tiling rules must not turn a tool into an independent column while its owner maps.
    if (pass.dragged || m_view.role().passiveUtility() || utility) {
      placement.setOpening(false);
    }

    m_view.chrome().showBorders(!m_view.role().scheduledFullscreen());

    // A tool that maps first still needs a temporary workspace while it waits for its owner.
    m_view.attachment().reconcile();
    if (!m_view.attachment().attached()) {
      admitToWorkspace(rule, pass.launchRuleOverride);
    }
    // Only independent windows apply opening placement rules, including maximize and fullscreen.
    const bool placed = !m_view.attachment().attached() && !utility;
    if (placed) {
      admitToScratchpad(pass);
    }
    if (pass.inScratchpad) {
      applyColumnExtent(rule);
    } else if (placed && rule.defaultPinned.value_or(false)) {
      placement.setPinned(true, false);
    }
    std::optional<std::array<int, 2>> floatingSize;
    if (placed && !placement.tiled() && !m_view.role().scheduledFullscreen() && !m_view.role().scheduledMaximized()) {
      floatingSize = sizeFloat(rule, configuredSize);
    }
    if (!placement.tiled() && !utility) {
      Workspace* workspace = m_view.ownWorkspace();
      const bool ordinary = workspace != nullptr
          && !pass.inScratchpad
          && !pass.dragged
          && !placement.pinned()
          && !rule.defaultFullscreen.value_or(false)
          && !rule.defaultMaximize.value_or(false)
          && !rule.defaultMaximizeToEdges.value_or(false)
          && !m_view.role().requestedFullscreen()
          && !(config().general.honorRestoredMaximize && m_view.role().requestedMaximized());
      m_view.floatingGeometry().place(
          rule.defaultPosition, floatingSize,
          ordinary ? std::optional{workspace->layoutConfig().newFloatingPlacement} : std::nullopt
      );
      // Enable + clip the float against its home output now that per-output
      // visibility is resolved data-side (no per-render-pass pass to do it).
      if (workspace != nullptr) {
        workspace->projection().sync(&m_view);
        // layoutAttach only handles tiled arrivals.
        workspace->exitFullscreenForIncomingView(&m_view);
      }
    }

    // Flush the rule opacity to scene buffers immediately so views on
    // inactive workspaces get the correct opacity when they become visible.
    m_view.opacity().open(rule);

    const bool launchSilent = settleLaunch(pass);
    m_view.updateForeignIdentity();
    m_view.foreign().syncState();
    focusOpening(pass, launchSilent);
    if (placed) {
      applyStates(pass);
    }
    return {
        .dragged = pass.dragged,
        .restoreTiled = pass.restoreTiled && !pass.inScratchpad,
        .warpPointer = pass.warpPointer,
    };
  }

  void OpeningRules::applySettled() {
    if (!m_view.mapped()) {
      return;
    }
    // Late app ID or title settlement may select opening rules, but identity hints changed after map must not select
    // new one-shot behavior. is_alone never selects opening settings: alone effects are applied and undone on every
    // change to the workspace's tiled set.
    const ResolvedWindowRule rule = m_view.rules().resolveOpening();
    const std::vector<ResolvedWindowRule>& history = m_view.rules().opening().history;
    // A late title must not apply placement rules to a tool still waiting for its owner.
    if (m_view.attachment().attached() || (m_view.role().xwayland() && m_view.attachment().wantsAttach())) {
      m_view.rules().recordOpening(rule);
      m_view.ruleEffects().apply();
      return;
    }
    const bool wasInScratchpad = m_scratchpads.contains(&m_view);
    const bool scratchpadChanged =
        unseenInitialRuleValue(rule.defaultScratchpad, history, &ResolvedWindowRule::defaultScratchpad);
    const bool defaultFloatingChanged =
        unseenInitialRuleValue(rule.defaultFloating, history, &ResolvedWindowRule::defaultFloating);
    const bool floatingWidthChanged = unseenInitialExtentValue(
        rule.defaultFloatingWidthPx, rule.defaultFloatingWidth, history, &ResolvedWindowRule::defaultFloatingWidthPx,
        &ResolvedWindowRule::defaultFloatingWidth
    );
    const bool floatingHeightChanged = unseenInitialExtentValue(
        rule.defaultFloatingHeightPx, rule.defaultFloatingHeight, history, &ResolvedWindowRule::defaultFloatingHeightPx,
        &ResolvedWindowRule::defaultFloatingHeight
    );
    const bool floatingPositionChanged =
        unseenInitialRuleValue(rule.defaultPosition, history, &ResolvedWindowRule::defaultPosition);
    bool floatingGeometryAppliedOnTransition = false;
    const bool enteringFloatingByRule =
        !wasInScratchpad && defaultFloatingChanged && *rule.defaultFloating && m_view.placement().tiled();
    const bool placementChanged =
        (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value())
        && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
             return previous.defaultOutput == rule.defaultOutput && previous.defaultWorkspace == rule.defaultWorkspace;
           });

    const bool namedScrollingColumnTupleUnseen =
        rule.defaultScrollingColumn.has_value()
        && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
             return previous.defaultScrollingColumn == rule.defaultScrollingColumn
                 && previous.defaultScrollingColumnOrder == rule.defaultScrollingColumnOrder;
           });
    const bool namedScrollingColumnNameChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn != m_columnName;
    const bool namedScrollingColumnOrderChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn == m_columnName;
    std::optional<NamedColumns::Change> namedScrollingColumnChange;
    if (namedScrollingColumnNameChanged) {
      namedScrollingColumnChange = NamedColumns::Change::Name;
    } else if (namedScrollingColumnOrderChanged) {
      namedScrollingColumnChange = NamedColumns::Change::Order;
    }
    if (namedScrollingColumnChange) {
      m_columnName = rule.defaultScrollingColumn;
      m_columnOrder = rule.defaultScrollingColumnOrder;
    }

    if (!wasInScratchpad && placementChanged && m_view.ownWorkspace() != nullptr) {
      const bool wasActivated = m_view.activation().activated();
      WorkspaceGroup* targetGroup = ruleWorkspaceGroup(m_workspaces, m_outputs, rule, m_view.ownWorkspace()->group());
      Workspace* target = ruleWorkspace(m_workspaces, targetGroup, rule);
      if (target != nullptr && target != m_view.ownWorkspace()) {
        m_view.setWorkspace(target, false);
        if (m_view.ownWorkspace() == target) {
          if (!enteringFloatingByRule) {
            target->layoutAttach(
                &m_view, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
            );
            if (m_view.placement().tiled() && m_view.role().scheduledMaximized() && !m_view.maximize().toEdges()) {
              m_view.maximize().set(true);
            }
          }
          if (wasActivated) {
            m_focus.focusView(&m_view);
          }
        }
      }
    }

    // Identity can arrive after map. Apply a newly selected one-shot value, but never replay a value already applied at
    // map over the user's later state.
    // Move first so a simultaneous floating-size rule resolves against the destination output.
    if (!wasInScratchpad && defaultFloatingChanged) {
      const bool wantFloat = *rule.defaultFloating;
      if (wantFloat) {
        m_view.placement().keepFloating();
      }
      if (wantFloat != !m_view.placement().tiled()) {
        if (wantFloat) {
          if (floatingWidthChanged) {
            m_view.floatingGeometry().setDefaultWidth(rule);
          }
          if (floatingHeightChanged) {
            m_view.floatingGeometry().setDefaultHeight(rule);
          }
          if (floatingPositionChanged) {
            m_view.floatingGeometry().setDefaultPosition(rule.defaultPosition);
          }
        }
        m_view.placement().setFloating(wantFloat);
        floatingGeometryAppliedOnTransition = wantFloat && !m_view.placement().tiled();
      }
    }

    if (namedScrollingColumnChange && m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->columnRuleChanged(
          m_view, rule.defaultScrollingExtentPx, rule.defaultScrollingExtent, *namedScrollingColumnChange
      );
    }

    std::optional<std::string_view> scratchpadTarget;
    if ((!wasInScratchpad || scratchpadChanged)
        && rule.defaultScratchpad
        && m_scratchpads.pads().find(*rule.defaultScratchpad) != nullptr) {
      scratchpadTarget = *rule.defaultScratchpad;
    } else if (wasInScratchpad) {
      scratchpadTarget = m_scratchpads.nameFor(&m_view);
    }
    const bool updateScratchpad =
        scratchpadTarget && (scratchpadChanged || (wasInScratchpad && (placementChanged || defaultFloatingChanged)));

    const bool enteringScratchpad = scratchpadTarget && m_scratchpads.nameFor(&m_view) != *scratchpadTarget;
    bool assignedScratchpad = false;
    if (updateScratchpad) {
      DesktopOutput* savedOutput = wasInScratchpad ? m_scratchpads.restoreOutputFor(&m_view) : nullptr;
      Workspace* targetWorkspace = !wasInScratchpad ? m_view.ownWorkspace() : nullptr;
      DesktopOutput* targetOutput = targetWorkspace != nullptr && targetWorkspace->group() != nullptr
          ? targetWorkspace->group()->output()
          : savedOutput;
      if (placementChanged) {
        WorkspaceGroup* fallbackGroup = targetOutput != nullptr ? m_workspaces.groupOn(targetOutput) : nullptr;
        WorkspaceGroup* targetGroup = ruleWorkspaceGroup(m_workspaces, m_outputs, rule, fallbackGroup);
        targetWorkspace = ruleWorkspace(m_workspaces, targetGroup, rule);
        targetOutput = targetGroup != nullptr ? targetGroup->output() : targetOutput;
      }
      if (targetOutput == nullptr) {
        targetOutput = m_view.currentOutput();
      }
      std::optional<bool> restoreTiled;
      if (!wasInScratchpad) {
        restoreTiled =
            m_view.placement().ownPinned() ? m_view.placement().restoresTiledOnUnpin() : m_view.placement().tiled();
      }
      if (defaultFloatingChanged) {
        restoreTiled = !*rule.defaultFloating;
      }
      if (targetOutput != nullptr) {
        const bool wasActivated = m_view.activation().activated();
        assignedScratchpad = m_scratchpads.assignAutomatic(
            &m_view, *scratchpadTarget, targetOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = targetOutput,
                .restoreWorkspace = targetWorkspace,
                .focusOrigin = m_view.currentOutput(),
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = !wasInScratchpad || placementChanged,
            }
        );
        if (assignedScratchpad
            && scratchpadChanged
            && rule.defaultFocused.value_or(false)
            && m_scratchpads.summon(*scratchpadTarget, targetOutput, &m_view)
            && wasActivated) {
          m_focus.focusView(&m_view);
        }
      }
    }
    const bool inScratchpad = wasInScratchpad || assignedScratchpad;
    if (!inScratchpad && unseenInitialRuleValue(rule.defaultPinned, history, &ResolvedWindowRule::defaultPinned)) {
      m_view.placement().setPinned(*rule.defaultPinned, false);
    }

    const bool defaultExtentChanged = unseenInitialExtentValue(
        rule.defaultScrollingExtentPx, rule.defaultScrollingExtent, history,
        &ResolvedWindowRule::defaultScrollingExtentPx, &ResolvedWindowRule::defaultScrollingExtent
    );
    // A late scratchpad rule can create a new column even when the extent was already applied on the workspace.
    if (defaultExtentChanged || (assignedScratchpad && enteringScratchpad)) {
      applyColumnExtent(rule);
    }
    if (defaultExtentChanged && !m_view.placement().tiled()) {
      m_view.placement().setSavedScrollingExtent(
          {.px = rule.defaultScrollingExtentPx, .fraction = rule.defaultScrollingExtent}
      );
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && (floatingWidthChanged || floatingHeightChanged)) {
      if (!m_view.placement().tiled()) {
        const wlr_box usable = m_view.floatingGeometry().usableArea();
        const auto size = m_view.floatingSize().ruleSize(rule, usable);
        auto [width, height] = m_view.floatingSize().current();
        if (floatingWidthChanged && size[0] > 0) {
          width = size[0];
        }
        if (floatingHeightChanged && size[1] > 0) {
          height = size[1];
        }
        if (width > 0 && height > 0) {
          m_view.drag().resetResizePhysics();
          m_view.floatingSize().request(width, height);
          if (m_view.floatingGeometry().memory().restoredOrigin(usable)) {
            m_view.floatingGeometry().clampPositionForSize(width, height);
            m_view.floatingGeometry().rememberPosition();
          } else {
            m_view.floatingGeometry().place(std::nullopt, std::array{width, height});
          }
        }
      } else {
        if (floatingWidthChanged) {
          m_view.floatingGeometry().setDefaultWidth(rule);
        }
        if (floatingHeightChanged) {
          m_view.floatingGeometry().setDefaultHeight(rule);
        }
      }
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && floatingPositionChanged) {
      if (!m_view.placement().tiled()) {
        m_view.drag().resetResizePhysics();
        m_view.floatingGeometry().place(rule.defaultPosition);
      } else {
        m_view.floatingGeometry().setDefaultPosition(rule.defaultPosition);
      }
    }

    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultFullscreen, history, &ResolvedWindowRule::defaultFullscreen)
        && *rule.defaultFullscreen
        && !m_view.role().scheduledFullscreen()) {
      m_view.fullscreen().set(true);
    }

    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultMaximizeToEdges, history, &ResolvedWindowRule::defaultMaximizeToEdges)
        && *rule.defaultMaximizeToEdges
        && !m_view.maximize().toEdges()) {
      m_view.maximize().setToEdges(true);
    }

    if (!inScratchpad
        && !m_view.opening().parented()
        && unseenInitialRuleValue(rule.defaultMaximize, history, &ResolvedWindowRule::defaultMaximize)
        && *rule.defaultMaximize
        && !m_view.role().scheduledMaximized()) {
      m_view.maximize().set(true);
    }

    // A later initial identity signal compares against every resolution already considered, so it cannot replay an
    // earlier one-shot value over intervening user state. Keep the latest resolution for later parent changes.
    m_view.rules().recordOpening(rule);

    // Dynamic effects use the current identity hints, including ones changed after map.
    m_view.ruleEffects().apply();
  }

} // namespace umbriel
