#include "view/rule_effects.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "core/state_events.h"
#include "overview/overview.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/effect_selection.h"
#include "view/animation_rules.h"
#include "view/client_frames.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <optional>
#include <string>
#include <tuple>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  RuleEffects::RuleEffects(View& view, const ViewServices& services)
      : m_view(view), m_outputs(services.scene.outputs), m_clock(services.scene.clock),
        m_effectRegistry(services.scene.effects), m_events(services.session.events),
        m_overview(services.desktop.overview), m_frames(services.frames), m_loop(services.protocols.loop),
        m_hooks(services.hooks) {}

  RuleEffects::~RuleEffects() { cancelEffectSelection(); }

  void RuleEffects::cancelEffectSelection() {
    if (m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
  }

  void RuleEffects::windowUnmapped() {
    cancelEffectSelection();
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

  void RuleEffects::refreshEffectSelection() {
    apply();
    m_view.scheduleFrame();
    m_events.changed(StateEvent::Windows);
  }

  void RuleEffects::onEffectSelectionIdle(void* data) {
    auto* self = static_cast<RuleEffects*>(data);
    self->m_effectSelectionIdle = nullptr;
    if (self->m_view.mapped()) {
      self->refreshEffectSelection();
    }
  }

  void
  RuleEffects::selectEffect(EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected) {
    EffectSlot& slot = m_view.effectBindings().slot(kind);
    const std::string& selector = selected ? *selected : fallback;
    const auto source = selected ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    const bool frame = m_effectRegistry.buildingFrame();
    if (frame) {
      if (slot.configuredSelector == selector && slot.configuredSource == source) {
        return;
      }
      if ((!selector.empty() && selector != kEffectOff) || !slot.name.empty() || !slot.pool.empty()) {
        if (m_effectSelectionIdle == nullptr) {
          m_effectSelectionIdle = wl_event_loop_add_idle(m_loop, onEffectSelectionIdle, this);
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
      m_hooks.resolveEffect(slot, kind, m_view.mapped());
    }
    if (m_view.mapped() && before != std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed)) {
      m_view.scheduleFrame();
      m_events.changed(StateEvent::Windows);
    }
  }

  void RuleEffects::applyEffects(const ResolvedWindowRule& rule) {
    selectEffect(EffectKind::Border, config().effects.border, rule.borderEffect);
    selectEffect(EffectKind::Window, config().effects.window, rule.windowEffect);
    selectEffect(EffectKind::Backdrop, config().effects.backdrop, rule.backdropEffect);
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
    if (!m_effectRegistry.buildingFrame()) {
      cancelEffectSelection();
    }
    const ResolvedWindowRule& rule = m_view.rules().resolved();
    const WindowRuleState state = m_view.rules().state();
    const bool focusChanged = m_appliedState.focused != state.focused;
    m_appliedState = state;
    m_appliedOutput = m_view.currentOutput();
    if (const bool allowed = rule.allowShortcutsInhibit.value_or(true); allowed != m_allowShortcutsInhibit) {
      m_allowShortcutsInhibit = allowed;
      m_hooks.shortcutsInhibitChanged();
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
      m_view.ownWorkspace()->syncViewPresentation(&m_view);
    }
    if (m_view.mapped()) {
      // Static effects and frozen clocks may never trigger another animation tick.
      m_view.effectBindings().sync();
      m_outputs.presentationChanged();
    }
  }

} // namespace umbriel
