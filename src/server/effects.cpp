#include "server/effects.h"

#include "config/config.h"
#include "config/resolve_outputs.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "output/output.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cassert>

namespace umbriel {
  namespace {
    constexpr Logger kLog("effects");
  } // namespace

  EffectHoldCounts EffectSelections::holdCounts(const EffectPool& pool, const EffectSlot* excluded) const {
    assert(!m_server.handlingOutputFrame());
    std::vector<const EffectSlot*> slots;
    if (isViewEffect(pool.kind)) {
      for (const auto& view : m_server.views()) {
        if (view->mapped()) {
          slots.push_back(&view->effectSlot(pool.kind));
        }
      }
    } else if (pool.kind == EffectKind::Screen) {
      for (const auto& output : m_server.outputs().all()) {
        slots.push_back(&output->screenEffectSlot());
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
    for (const auto& view : m_server.views()) {
      if (view->mapped()) {
        for (const auto kind : kViewEffectKinds) {
          add(view->effectSlot(kind));
        }
      }
    }
    for (const auto& output : m_server.outputs().all()) {
      add(output->screenEffectSlot());
    }
    add(m_cursor);
    return selectors;
  }

  std::vector<View*> EffectSelections::sortedViews() const {
    std::vector<View*> sorted;
    for (const auto& view : m_server.views()) {
      if (view->mapped()) {
        sorted.push_back(view.get());
      }
    }
    std::ranges::stable_sort(sorted, [](const View* lhs, const View* rhs) {
      const char* left = lhs->extForeignIdentifier();
      const char* right = rhs->extForeignIdentifier();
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

  void EffectSelections::resolveOutput(Output& output) {
    EffectSlot& slot = output.screenEffectSlot();
    const OutputRule* rule = findOutputRule(config(), output.identity());
    const bool overridden = rule != nullptr && rule->screenEffect.has_value();
    slot.configuredSelector = overridden ? *rule->screenEffect : config().effects.screen;
    slot.configuredSource = overridden ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
    const bool castOverridden = rule != nullptr && rule->screenCastEffect.has_value();
    const std::string& cast = castOverridden ? *rule->screenCastEffect : config().effects.screenCast;
    // Swapped in the selector, not at bind time, so a pool keeps its pick per selector and IPC shows what runs.
    if (!cast.empty() && cast != kEffectOff && m_server.captureSessions().captures(output.wlr())) {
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
      const char* id = view->extForeignIdentifier();
      const std::string owner = "window " + std::string(id != nullptr ? id : "<unidentified>");
      for (const auto kind : kViewEffectKinds) {
        prune(view->effectSlot(kind), kind, owner);
      }
    }
    std::vector<Output*> sorted;
    for (const auto& output : m_server.outputs().all()) {
      prune(output->screenEffectSlot(), EffectKind::Screen, "output " + std::string(output->identity().connector));
      sorted.push_back(output.get());
    }
    std::ranges::sort(sorted, {}, [](const Output* output) { return output->identity().connector; });
    prune(m_cursor, EffectKind::Cursor, "cursor");
    for (Output* output : sorted) {
      resolveOutput(*output);
    }
    resolveCursor();
    // Pruning can change source before the later rule refresh sees it; overlay
    // metadata can change without changing the selected border name.
    m_server.stateEvents().changed(StateEvent::Windows);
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
