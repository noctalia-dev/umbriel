#include "view/opening_placement.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/session_state.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/rule_destination.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string_view>
#include <utility>

namespace umbriel {

  OpeningPlacement::OpeningPlacement(
      View& view, const OpeningDestinations& destinations, const SessionState& session, wl_event_loop* loop
  )
      : m_view(view), m_outputs(destinations.outputs), m_session(session), m_workspaces(destinations.workspaces),
        m_scratchpads(destinations.scratchpads), m_loop(loop) {}

  OpeningPlacement::~OpeningPlacement() { clear(true, true); }

  Workspace* OpeningPlacement::launchWorkspace() const {
    const auto anchor = m_anchor.lock();
    return anchor != nullptr ? anchor->workspace : nullptr;
  }

  void OpeningPlacement::inheritScratchpad(const Workspace& workspace, std::string_view scratchpad) {
    m_anchor = workspace.reserveForLaunch();
    m_scratchpad = scratchpad;
    m_pending = Origin::FocusedApp;
  }

  bool OpeningPlacement::overriddenBy(const ResolvedWindowRule& rule) const {
    return m_pending
        && (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value() || rule.defaultScratchpad.has_value());
  }

  std::string_view OpeningPlacement::scratchpadFor(const ResolvedWindowRule& rule) const {
    if (rule.defaultScratchpad) {
      return *rule.defaultScratchpad;
    }
    if (m_pending && !overriddenBy(rule) && !rule.defaultPinned.value_or(false)) {
      return m_scratchpad;
    }
    return {};
  }

  void OpeningPlacement::windowUnmapped() {
    m_parentRequested = false;
    m_token.reset();
  }

  bool OpeningPlacement::attachOrphan() {
    const bool wasFloating = m_view.placement().floating();
    const bool wasPositioned = m_view.motion().positioned();
    const ResolvedWindowRule rule = m_view.rules().resolved();
    if (!attach(rule, LayoutAttachOrigin::ExistingView)) {
      return false;
    }
    if (wasFloating) {
      if (wasPositioned) {
        m_view.floatingGeometry().restorePosition(false);
      } else {
        m_view.floatingGeometry().place(rule.defaultPosition);
      }
      if (m_view.ownWorkspace() != nullptr) {
        m_view.ownWorkspace()->projection().sync(&m_view);
      }
    }
    return true;
  }

  bool OpeningPlacement::attach(const ResolvedWindowRule& rule, LayoutAttachOrigin origin) {
    DesktopOutput* preferred = preferredOutput(rule);
    WorkspaceGroup* preferredGroup = preferred != nullptr ? m_workspaces.groupOn(preferred) : nullptr;
    WorkspaceGroup* targetGroup = ruleWorkspaceGroup(m_workspaces, m_outputs, rule, preferredGroup);
    Workspace* target = ruleWorkspace(m_workspaces, targetGroup, rule);
    if (target == nullptr) {
      return false;
    }
    m_view.setWorkspace(target, false, origin);
    if (m_view.ownWorkspace() != target) {
      return false;
    }
    if (origin == LayoutAttachOrigin::OpeningView && !rule.defaultScratchpad) {
      m_view.alone().registerOpeningColumn();
    }
    target->layoutAttach(&m_view, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, origin);
    return true;
  }

  bool OpeningPlacement::assign(
      std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
      std::string_view scratchpad, bool floating
  ) {
    Workspace* target = workspace != nullptr ? workspace->workspace : nullptr;
    if (token.empty()
        || target == nullptr
        || m_view.mapped()
        || m_view.everMapped()
        || m_pending
        || m_token.has_value()) {
      return false;
    }
    wl_event_source* timer = nullptr;
    if (timeoutMsec > 0) {
      timer = wl_event_loop_add_timer(m_loop, onTimeout, &m_view);
      if (timer == nullptr || wl_event_source_timer_update(timer, static_cast<int>(timeoutMsec)) < 0) {
        if (timer != nullptr) {
          wl_event_source_remove(timer);
        }
        return false;
      }
    }
    m_reservation = std::move(workspace);
    ++m_reservation->pendingViews;
    m_anchor = m_reservation;
    m_scratchpad = scratchpad;
    m_floating = floating;
    m_token = token;
    m_pending = Origin::Token;
    m_timer = timer;
    if (target->group() != nullptr) {
      target->group()->restoreLaunchWorkspace(*target);
    }
    return true;
  }

  bool OpeningPlacement::consumeActivation(std::string_view token) {
    if (!m_token || *m_token != token) {
      return false;
    }
    if (m_view.everMapped() && !m_view.mapped()) {
      m_token.reset();
      return false;
    }
    m_token.reset();
    return true;
  }

  bool OpeningPlacement::cancel(std::string_view token) {
    if (!m_token || *m_token != token) {
      return false;
    }
    clear(true, true);
    return true;
  }

  void OpeningPlacement::clear(bool reconcile, bool clearToken) {
    Workspace* workspace = m_reservation != nullptr ? m_reservation->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
      m_timer = nullptr;
    }
    if (m_reservation != nullptr) {
      --m_reservation->pendingViews;
      m_reservation.reset();
    }
    m_anchor.reset();
    m_scratchpad.clear();
    m_floating = false;
    m_pending.reset();
    if (clearToken) {
      m_token.reset();
    }
    if (reconcile && group != nullptr && !m_session.stopping()) {
      group->reconcileDynamic();
    }
  }

  int OpeningPlacement::onTimeout(void* data) {
    auto* self = static_cast<View*>(data);
    self->opening().clear(true, true);
    return 0;
  }

  void OpeningPlacement::deferActivation(bool trusted) {
    // A trusted launch request wins if clients race multiple tokens during role creation. An untrusted request must
    // not downgrade it before the first buffer arrives.
    if (trusted || !m_deferredActivation.has_value()) {
      m_deferredActivation = trusted;
    }
  }

  wlr_box OpeningPlacement::usableArea(DesktopOutput* targetOutput) const {
    const wlr_cursor* cursor = m_outputs.pointer();
    if (targetOutput == nullptr) {
      return m_outputs.usableAreaAt(cursor->x, cursor->y);
    }
    wlr_box usable = targetOutput->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      wlr_output_layout_get_box(m_outputs.layout(), targetOutput->wlr(), &usable);
    }
    if (usable.width <= 0 || usable.height <= 0) {
      usable = m_outputs.usableAreaAt(cursor->x, cursor->y);
    }
    return usable;
  }

  DesktopOutput* OpeningPlacement::preferredOutput(const ResolvedWindowRule& rule) const {
    if (!rule.defaultOutput && !rule.defaultWorkspace && !rule.defaultScratchpad) {
      if (DesktopOutput* requested = m_view.fullscreen().requestedOutput()) {
        return requested;
      }
    }
    return m_outputs.preferred();
  }

  DesktopOutput* OpeningPlacement::predictedOutput(const ResolvedWindowRule& rule) const {
    // Before map a requested parent stands in for the attachment.
    if (m_view.attachment().attached()) {
      return m_view.currentOutput();
    }
    if (parented() && (config().general.attachModalDialogs || m_view.role().positionedUtility())) {
      if (const View* parent = m_view.attachment().shellParent(); parent != nullptr) {
        return parent->currentOutput();
      }
    }
    DesktopOutput* preferred = preferredOutput(rule);
    Workspace* target = nullptr;
    if (!overriddenBy(rule)) {
      target = m_view.ownWorkspace() != nullptr ? m_view.ownWorkspace() : launchWorkspace();
    }
    WorkspaceGroup* group = target != nullptr ? target->group() : nullptr;
    if (target == nullptr) {
      // Only the placement that settles may create a named workspace.
      group = ruleWorkspaceGroup(
          m_workspaces, m_outputs, rule, preferred != nullptr ? m_workspaces.groupOn(preferred) : nullptr,
          MissingWorkspace::Predict
      );
    }
    DesktopOutput* output = group != nullptr ? group->output() : preferred;
    if (const std::string_view scratchpad = scratchpadFor(rule);
        !scratchpad.empty() && m_scratchpads.pads().find(scratchpad) != nullptr) {
      output = m_scratchpads.pads().presentationOutput(scratchpad, output);
    }
    return output;
  }

  ResolvedWindowRule OpeningPlacement::resolveRules(const WindowRuleState& state) const {
    const auto resolveForOutput = [&](const DesktopOutput* output) { return m_view.rules().resolve(state, output); };

    // The first pass runs without an output: the placement rules alone pick where the window opens, which is the
    // output `match.output` then tests. Follow the placement each resolution predicts until it settles. Configs whose
    // output rules move the window in a circle have no fixed point, so remember the first move and fall back to the
    // rules on its destination with that move's placement fields preserved.
    DesktopOutput* openingOutput = predictedOutput(resolveForOutput(nullptr));
    DesktopOutput* current = openingOutput;
    std::set<DesktopOutput*> visited;
    ResolvedWindowRule openingRule;
    DesktopOutput* openingDestination = nullptr;
    while (true) {
      if (!visited.insert(current).second) {
        break;
      }
      ResolvedWindowRule candidate = resolveForOutput(current);
      DesktopOutput* next = predictedOutput(candidate);
      if (current == openingOutput) {
        openingRule = candidate;
        openingDestination = next;
      }
      if (next == current) {
        return candidate;
      }
      if (visited.contains(next)) {
        break;
      }
      current = next;
    }

    ResolvedWindowRule fallback = resolveForOutput(openingDestination);
    fallback.defaultOutput = openingRule.defaultOutput;
    fallback.defaultWorkspace = openingRule.defaultWorkspace;
    fallback.defaultScratchpad = openingRule.defaultScratchpad;
    fallback.defaultPinned = openingRule.defaultPinned;
    return fallback;
  }

  bool OpeningPlacement::looksTiled() const { return !parented() && m_view.role().looksTiled(); }

  void OpeningPlacement::recordParentRequest(bool parentRequested) {
    // Once mapped, wlroots' normal parent state is authoritative. Retire the
    // opening hint on any later request, especially an explicit null parent.
    m_parentRequested = !m_view.mapped() && parentRequested;
  }

  bool OpeningPlacement::parented() const { return m_view.role().parentRequested() || m_parentRequested; }

} // namespace umbriel
