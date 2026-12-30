#include "view/rule_effects.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/animation_clock.h"
#include "overview/overview.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_selection.h"
#include "view/animation_rules.h"
#include "view/client_frames.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <optional>
#include <string>
#include <tuple>

namespace umbriel {

  RuleEffects::RuleEffects(
      View& view, const DesktopOutputs& outputs, AnimationClock& clock, Overview& overview, ClientFrames& frames,
      const std::function<void()>& shortcutsInhibitChanged
  )
      : m_view(view), m_outputs(outputs), m_clock(clock), m_overview(overview), m_frames(frames),
        m_shortcutsInhibitChanged(shortcutsInhibitChanged) {}

  void RuleEffects::windowUnmapped() {
    m_appliedState = {};
    m_appliedOutput = nullptr;
  }

  void RuleEffects::refreshStartup() {
    m_view.rules().invalidate();
    if (m_view.mapped()) {
      apply();
    }
  }

  void RuleEffects::refreshState(bool present) {
    // Workspace privacy can change even when every window-rule selector stays the same.
    m_view.refreshCaptureProtection();
    m_view.minimize().syncEligibility();
    if (m_view.mapped() && (m_appliedState != m_view.rules().state() || m_appliedOutput != m_view.currentOutput())) {
      apply(present);
    }
    // Attached dialogs have no layout membership of their own. Their workspace follows this view, including
    // same-output moves that change neither output nor focus, so refresh their cached rules with the parent.
    for (View* attachment : m_view.attachment().children()) {
      attachment->ruleEffects().refreshState();
    }
  }

  void RuleEffects::applyEffects(const ResolvedWindowRule& rule) {
    m_view.effectBindings().followRule(rule);
    ViewEffects& effects = m_view.effectBindings().effects();
    const bool backdropChanged = effects.backdropName() != effects.slot(EffectKind::Backdrop).effectiveName();
    effects.syncNames(config().effects);
    // Tile spacing stays on the global border width, so a decoration change redraws this window without an arrange.
    ViewChrome& chrome = m_view.chrome();
    const bool ringChanged = chrome.decoration().applyRule(rule, effects.backdropName());
    const bool paddingChanged = chrome.decoration().setBorderPadding(effects.borderPadding());
    if (ringChanged || paddingChanged) {
      chrome.updateBorderGeometry();
      chrome.applyCornerRadius();
      chrome.updateShadow();
    }
    if ((paddingChanged || backdropChanged) && m_overview.active()) {
      // Overview cards lay out their rings from the padding and their blur node from the backdrop.
      m_overview.onViewPresentationChanged(&m_view);
      m_view.scheduleFrame();
    }
  }

  void RuleEffects::apply(bool present) {
    const ResolvedWindowRule& rule = m_view.rules().resolved();
    const WindowRuleState state = m_view.rules().state();
    const bool focusChanged = m_appliedState.focused != state.focused;
    m_appliedState = state;
    m_appliedOutput = m_view.currentOutput();
    if (const bool allowed = rule.allowShortcutsInhibit.value_or(true); allowed != m_allowShortcutsInhibit) {
      m_allowShortcutsInhibit = allowed;
      m_shortcutsInhibitChanged();
    }
    m_view.chrome().applyRule(rule);
    const ViewEffects& effects = m_view.effectBindings().effects();
    const bool hadBackdrop = !effects.backdropName().empty();
    applyEffects(rule);

    RuleFade fade{
        .animation = ruledWindowsOpacity(rule),
        .nowMsec = static_cast<double>(m_clock.nowMsec()),
        .focusChanged = focusChanged,
    };
    fade.animate = m_view.mapped() && config().animation.enabled && fade.animation.enabled;
    m_view.opacity().followRule(rule, fade);
    m_view.blur().followRule(rule, fade);
    m_view.focusChrome().retargetBorder(focusChanged);
    // A rule selected by state or title can change the dim amount without a focus change.
    m_view.focusChrome().retargetShade(false);
    m_view.opacity().reapply();
    m_view.capture().setRuleBlocked(rule.blockCapture.value_or(false));
    m_view.refreshCaptureProtection();
    if (const bool backgroundRender = rule.backgroundRender.value_or(false); backgroundRender != m_backgroundRender) {
      m_backgroundRender = backgroundRender;
      m_frames.scheduleSuspensionSync();
    }
    m_view.presentation().syncFullscreenOpaque();
    m_view.opacity().updateDimBehind();
    m_view.blur().update();
    if (hadBackdrop || !effects.backdropName().empty()) {
      m_view.role().forEachPopupSurface(
          [](wlr_surface* surface, int, int, void*) {
            if (Popup* popup = Popup::fromSurface(surface)) {
              popup->updateBlur();
            }
          },
          nullptr
      );
    }
    // The blur update creates the full node box. Re-apply the owning output's clip immediately, because focus, title,
    // and app-id rule refreshes do not necessarily produce a later surface commit or layout pass.
    if (present && m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->projection().sync(&m_view);
    }
    if (m_view.mapped()) {
      // Static effects and frozen clocks may never trigger another animation tick.
      m_view.effectBindings().sync();
      m_outputs.presentationChanged();
    }
  }

} // namespace umbriel
