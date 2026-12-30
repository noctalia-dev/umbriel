#include "view/effect_selections.h"

#include "config/config.h"
#include "config/resolve_outputs.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "core/state_events.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/output_effects.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace umbriel {
  namespace {
    constexpr Logger kLog("effects");
  } // namespace

  EffectSelections::EffectSelections(
      const ViewRegistry& views, const DesktopOutputs& outputs, const EffectRegistry& programs,
      const StateEvents& events, std::function<bool(const wlr_output*)> captured
  )
      : m_views(views), m_outputs(outputs), m_programs(programs), m_events(events), m_captured(std::move(captured)) {}

  EffectHoldCounts EffectSelections::holdCounts(const EffectPool& pool, const EffectSlot* excluded) const {
    assert(!m_programs.buildingFrame());
    std::vector<const EffectSlot*> slots;
    if (isViewEffect(pool.kind)) {
      for (const auto& view : m_views.all()) {
        if (view->mapped()) {
          slots.push_back(&view->effectBindings().slot(pool.kind));
        }
      }
    } else if (pool.kind == EffectKind::Screen) {
      for (DesktopOutput* output : m_outputs.all()) {
        slots.push_back(&output->effects().screenSlot());
      }
    } else if (pool.kind == EffectKind::Cursor) {
      slots.push_back(&m_cursor);
    }
    return effectPoolHoldCounts(pool, slots, excluded);
  }

  std::vector<std::string> EffectSelections::runtimeSelectors() const {
    std::vector<std::string> selectors;
    const auto add = [&](const EffectSlot& slot) {
      if (slot.runtimeSelector) {
        selectors.push_back(*slot.runtimeSelector);
      }
    };
    for (const auto& view : m_views.all()) {
      if (view->mapped()) {
        for (const auto kind : kViewEffectKinds) {
          add(view->effectBindings().slot(kind));
        }
      }
    }
    for (DesktopOutput* output : m_outputs.all()) {
      add(output->effects().screenSlot());
    }
    add(m_cursor);
    return selectors;
  }

  std::vector<View*> EffectSelections::sortedViews() const {
    std::vector<View*> sorted;
    for (const auto& view : m_views.all()) {
      if (view->mapped()) {
        sorted.push_back(view.get());
      }
    }
    std::ranges::stable_sort(sorted, [](const View* lhs, const View* rhs) {
      const char* left = lhs->foreign().identifier();
      const char* right = rhs->foreign().identifier();
      if (left == nullptr || right == nullptr) {
        return left != nullptr && right == nullptr;
      }
      return std::string_view(left) < std::string_view(right);
    });
    return sorted;
  }

  void EffectSelections::resolve(EffectSlot& slot, EffectKind kind, bool active) {
    const Effects& settings = config().effects;
    EffectHoldCounts counts;
    // Restoring a cached member never needs a walk of other owners.
    if (const EffectPool* pool = findEffectPool(settings, slot.selector());
        active && pool != nullptr && pool->kind == kind && !pool->members.empty()) {
      const auto remembered = slot.history.find(pool->name);
      const bool rememberedValid =
          remembered != slot.history.end() && std::ranges::contains(pool->members, remembered->second);
      if (!std::ranges::contains(pool->members, slot.name) && !rememberedValid) {
        counts = holdCounts(*pool, &slot);
      }
    }
    m_policy.resolve(slot, settings, kind, counts, active);
  }

  void EffectSelections::resolveOutput(DesktopOutput& output) {
    EffectSlot& slot = output.effects().screenSlot();
    const OutputRule* rule = findOutputRule(config(), output.identity());
    const bool overridden = rule != nullptr && rule->screenEffect.has_value();
    slot.configuredSelector = overridden ? *rule->screenEffect : config().effects.screen;
    slot.configuredSource = overridden ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    const bool castOverridden = rule != nullptr && rule->screenCastEffect.has_value();
    const std::string& cast = castOverridden ? *rule->screenCastEffect : config().effects.screenCast;
    // Swapped in the selector, not at bind time, so a pool keeps its pick per selector and IPC shows what runs.
    if (!cast.empty() && cast != kEffectOff && m_captured(output.wlr())) {
      slot.configuredSelector = cast;
      slot.configuredSource = castOverridden ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    }
    resolve(slot, EffectKind::Screen);
  }

  void EffectSelections::resolveCursor() {
    m_cursor.configuredSelector = config().effects.cursor;
    resolve(m_cursor, EffectKind::Cursor);
  }

  void EffectSelections::reconcile() {
    const Effects& settings = config().effects;
    m_policy.reconcile(settings);
    const auto prune = [&](EffectSlot& slot, EffectKind kind, std::string_view owner) {
      if (const auto dropped = m_policy.prune(slot, settings, kind)) {
        kLog.warn("{}: dropping invalid {} effect override '{}'", owner, effectKindName(kind), *dropped);
      }
    };
    for (View* view : sortedViews()) {
      const char* id = view->foreign().identifier();
      const std::string owner = "window " + std::string(id != nullptr ? id : "<unidentified>");
      for (const auto kind : kViewEffectKinds) {
        prune(view->effectBindings().slot(kind), kind, owner);
      }
    }
    std::vector<DesktopOutput*> sorted;
    for (DesktopOutput* output : m_outputs.all()) {
      prune(output->effects().screenSlot(), EffectKind::Screen, "output " + std::string(output->identity().connector));
      sorted.push_back(output);
    }
    std::ranges::sort(sorted, {}, [](const DesktopOutput* output) { return output->identity().connector; });
    prune(m_cursor, EffectKind::Cursor, "cursor");
    for (DesktopOutput* output : sorted) {
      resolveOutput(*output);
    }
    resolveCursor();
    // Pruning can change source before the later rule refresh sees it; overlay
    // metadata can change without changing the selected border name.
    m_events.changed(StateEvent::Windows);
  }

  EffectSlotActionResult
  EffectSelections::apply(EffectSlot& slot, EffectKind kind, EffectSlotAction action, std::string_view argument) {
    std::string_view selector = argument;
    if (action == EffectSlotAction::Reset) {
      selector = slot.configuredSelector;
    } else if (argument.empty()) {
      selector = slot.selector();
    }
    const EffectPool* pool = findEffectPool(config().effects, selector);
    const EffectHoldCounts counts = pool != nullptr ? holdCounts(*pool, &slot) : EffectHoldCounts{};
    return m_policy.apply(slot, config().effects, kind, action, argument, counts);
  }
} // namespace umbriel
