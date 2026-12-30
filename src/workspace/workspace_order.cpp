#include "workspace/workspace_order.h"

#include "config/store.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <optional>

namespace umbriel {

  bool emptyAnonymous(const Workspace& workspace) { return !workspace.named() && !workspace.occupancy().occupied(); }

  size_t workspaceInsertIndex(WorkspaceStrip strip, const Workspace& incoming, bool dynamic, const Workspace* active) {
    if (strip.empty()) {
      return 0;
    }
    const bool leadingEmpty = dynamic && config().workspaces.emptyAbove && emptyAnonymous(*strip.front());
    const bool trailingEmpty = dynamic && emptyAnonymous(*strip.back()) && (!leadingEmpty || strip.size() > 1);
    const size_t start = leadingEmpty ? 1 : 0;
    const size_t end = trailingEmpty ? strip.size() - 1 : strip.size();

    if (!incoming.named()) {
      return dynamic || active == nullptr ? end : std::min(active->index() + 1, end);
    }

    const std::optional<int> incomingOrder = incoming.order();
    std::optional<size_t> afterPredecessor;
    for (size_t i = start; i < end; ++i) {
      const Workspace& existing = *strip[i];
      if (!existing.named()) {
        continue;
      }
      if (incomingOrder && (!existing.order() || *incomingOrder < *existing.order())) {
        return dynamic ? afterPredecessor.value_or(i) : i;
      }
      afterPredecessor = i + 1;
    }
    // An occupied anonymous workspace must not push an ordered name beyond its named predecessor.
    return dynamic && incomingOrder && afterPredecessor ? *afterPredecessor : end;
  }

  std::vector<std::string> workspaceLabels(WorkspaceStrip strip) {
    std::vector<std::string> taken;
    taken.reserve(strip.size());
    for (const auto& workspace : strip) {
      if (workspace->named()) {
        taken.push_back(workspace->name());
      }
    }
    std::vector<std::string> labels;
    labels.reserve(strip.size());
    for (size_t index = 0; index < strip.size(); ++index) {
      if (strip[index]->named()) {
        labels.push_back(strip[index]->name());
        continue;
      }
      size_t position = index + 1;
      while (std::ranges::contains(taken, std::to_string(position))) {
        ++position;
      }
      taken.push_back(std::to_string(position));
      labels.push_back(taken.back());
    }
    return labels;
  }

  EmptyKeepers emptyKeepers(WorkspaceStrip strip, Workspace* active, bool emptyAbove) {
    EmptyKeepers keepers;
    if (emptyAbove && !strip.empty() && emptyAnonymous(*strip.front())) {
      keepers.front = strip.front().get();
    }
    if (active != nullptr && emptyAnonymous(*active)) {
      keepers.active = active;
    }
    if (keepers.active != nullptr && keepers.active != keepers.front) {
      const auto position = std::ranges::find(strip, keepers.active, &std::unique_ptr<Workspace>::get);
      if (position == strip.end()
          || std::all_of(position + 1, strip.end(), [](const auto& workspace) { return emptyAnonymous(*workspace); })) {
        keepers.back = keepers.active;
      }
    }
    if (keepers.back == nullptr
        && !strip.empty()
        && emptyAnonymous(*strip.back())
        && strip.back().get() != keepers.front) {
      keepers.back = strip.back().get();
    }
    return keepers;
  }

} // namespace umbriel
