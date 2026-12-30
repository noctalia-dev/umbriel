#include "server/actions/targets.h"

#include "config/store.h"
#include "core/output_identity.h"
#include "focus/focus_manager.h"
#include "output/direction.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <cstddef>
#include <optional>
#include <variant>

namespace umbriel {

  namespace {
    // The outputs with a place in the layout, and `reference` among them.
    struct PlacedOutputs {
      std::vector<DesktopOutput*> outputs;
      std::vector<OutputBox> boxes;
      std::optional<size_t> reference;
    };

    PlacedOutputs placedOutputs(const DesktopOutputs& all, const DesktopOutput* reference) {
      PlacedOutputs placed;
      for (DesktopOutput* output : all.all()) {
        wlr_box box{};
        wlr_output_layout_get_box(all.layout(), output->wlr(), &box);
        if (box.width <= 0 || box.height <= 0) {
          continue;
        }
        if (output == reference) {
          placed.reference = placed.outputs.size();
        }
        placed.outputs.push_back(output);
        placed.boxes.push_back({box.x, box.y, box.width, box.height});
      }
      return placed;
    }
  } // namespace

  // Window ids are ext-foreign-toplevel identifiers, the same strings clients receive from the protocol and the IPC
  // surface reuses.
  std::expected<View*, std::string> ActionTargets::window(std::string_view id) const {
    for (const auto& view : m_desktop.views.all()) {
      const char* identifier = view->mapped() ? view->foreign().identifier() : nullptr;
      if (identifier != nullptr && id == identifier) {
        return view.get();
      }
    }
    return std::unexpected("unknown window: " + std::string(id));
  }

  View* ActionTargets::focusedPlacement(FocusSource source) const {
    const auto root = [](View* view) { return view != nullptr ? view->attachment().root() : nullptr; };
    switch (source) {
    case FocusSource::Seat:
      return root(m_focus.window());
    case FocusSource::Scratchpad:
      return root(m_focus.scratchpadWindow());
    case FocusSource::Workspace: {
      if (m_focus.seatWindow() == nullptr && m_focus.scratchpadHoldsFocus()) {
        return nullptr;
      }
      const Workspace* active = m_desktop.workspaces.active();
      return active != nullptr ? active->focusedView() : nullptr;
    }
    case FocusSource::Layout: {
      const Workspace* target = workspace();
      return target != nullptr ? target->focusedView() : nullptr;
    }
    case FocusSource::Recent:
      for (const auto& view : m_desktop.views.placementRoots()) {
        if (view->mapped() && !view->minimize().minimized() && view->onActiveWorkspace()) {
          return view.get();
        }
      }
      return nullptr;
    }
    return nullptr;
  }

  std::expected<View*, std::string> ActionTargets::placement(std::string_view id) const {
    if (!id.empty()) {
      return window(id).transform([](View* view) { return view->attachment().root(); });
    }
    if (View* view = focusedPlacement()) {
      return view;
    }
    return std::unexpected(std::string("no focused window"));
  }

  std::expected<View*, std::string> ActionTargets::client(std::string_view id) const {
    return id.empty() ? std::expected<View*, std::string>(m_focus.window()) : window(id);
  }

  Workspace* ActionTargets::pointerWorkspace() const {
    if (const View* view = m_focus.scratchpadWindow()) {
      return view->workspace();
    }
    if (const std::string_view name =
            m_desktop.scratchpads.pads().activeOn(DesktopOutput::from(m_outputs.preferredWlr()));
        !name.empty() && m_focus.seatWindow() == nullptr) {
      return m_desktop.scratchpads.pads().workspaceOf(name);
    }
    return m_desktop.workspaces.active();
  }

  Workspace* ActionTargets::workspace() const {
    const View* focused = m_focus.seatWindow();
    Workspace* workspace = focused != nullptr ? focused->workspace() : nullptr;
    if (workspace == nullptr) {
      return pointerWorkspace();
    }
    // Pinned windows can retain membership in an inactive workspace on their output.
    if (!workspace->scratchpad()) {
      return workspace->attached() ? workspace->group()->active() : pointerWorkspace();
    }
    return workspace;
  }

  Workspace* ActionTargets::focusWorkspace(const Keybind& bind) const {
    return bind.wheel != WheelDirection::None ? pointerWorkspace() : workspace();
  }

  std::expected<Workspace*, std::string> ActionTargets::workspaceAt(const WorkspaceArg& selector) const {
    const DesktopOutput* output = m_outputs.preferred();
    if (!selector.output.empty()) {
      output = m_outputs.named(selector.output);
      if (output == nullptr) {
        return std::unexpected("unknown output: " + selector.output);
      }
      if (m_desktop.workspaces.groupOn(output) == nullptr) {
        return std::unexpected("output has no workspace group: " + selector.output);
      }
    }
    const auto* index = std::get_if<WorkspaceIndex>(&selector.reference);
    if (index == nullptr) {
      return std::unexpected(std::string("action carries an invalid workspace selector"));
    }
    const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
    Workspace* target = index->value > 0 && group != nullptr ? group->workspaceAtClamped(index->value - 1) : nullptr;
    if (target == nullptr) {
      return std::unexpected(
          selector.output.empty()
              ? "unknown workspace position: " + std::to_string(index->value)
              : "unknown workspace on output " + selector.output + ": " + std::to_string(index->value)
      );
    }
    return target;
  }

  std::expected<Workspace*, std::string> ActionTargets::anyWorkspace(const WorkspaceArg& selector) const {
    const auto* name = std::get_if<WorkspaceName>(&selector.reference);
    if (name == nullptr) {
      return workspaceAt(selector);
    }
    if (Workspace* existing = m_desktop.workspaces.findByName(name->value)) {
      return existing;
    }
    return std::unexpected("unknown workspace: " + name->value);
  }

  std::expected<Workspace*, std::string> ActionTargets::shownWorkspace(const WorkspaceArg& selector) const {
    auto found = anyWorkspace(selector);
    if (found && !(*found)->attached()) {
      return std::unexpected("workspace is not attached to any output: " + (*found)->name());
    }
    return found;
  }

  std::expected<Workspace*, std::string> ActionTargets::workspaceToShow(const WorkspaceArg& selector) {
    const auto* name = std::get_if<WorkspaceName>(&selector.reference);
    if (name == nullptr) {
      return workspaceAt(selector);
    }
    if (Workspace* existing = m_desktop.workspaces.findByName(name->value);
        existing != nullptr && existing->attached()) {
      return existing;
    }
    return m_desktop.workspaces.planCreation(name->value, selector.create, m_outputs.preferred())
        .and_then([this](const auto& plan) { return m_desktop.workspaces.materialize(plan); });
  }

  Workspace* ActionTargets::workspaceById(std::string_view id, std::string_view connector) const {
    const DesktopOutput* output = m_outputs.named(connector);
    if (output == nullptr || connector != output->wlr()->name) {
      return nullptr;
    }
    const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
    for (size_t index = 0; group != nullptr && index < group->workspaceCount(); ++index) {
      if (Workspace* workspace = group->workspaceAt(index); workspace->id() == id) {
        return workspace;
      }
    }
    return nullptr;
  }

  DesktopOutput* ActionTargets::output() const {
    const Workspace* target = workspace();
    return target != nullptr && !target->scratchpad() && target->attached() ? target->group()->output()
                                                                            : m_outputs.preferred();
  }

  std::vector<DesktopOutput*> ActionTargets::outputsNamed(std::string_view name) const {
    std::vector<DesktopOutput*> matches;
    for (DesktopOutput* output : m_outputs.all()) {
      if (name.empty() || outputNameMatch(output->identity(), name) != OutputNameMatch::None) {
        matches.push_back(output);
      }
    }
    return matches;
  }

  std::expected<DesktopOutput*, std::string> ActionTargets::outputOrFocused(std::string_view name) const {
    if (name.empty()) {
      if (DesktopOutput* output = m_outputs.preferred()) {
        return output;
      }
      return std::unexpected(std::string("no focused output"));
    }
    for (DesktopOutput* output : m_outputs.all()) {
      if (outputNameMatch(output->identity(), name) != OutputNameMatch::None) {
        return output;
      }
    }
    return std::unexpected("unknown output: " + std::string(name));
  }

  std::expected<DesktopOutput*, std::string> ActionTargets::uniqueOutput(std::string_view name) const {
    DesktopOutput* described = nullptr;
    bool ambiguous = false;
    for (DesktopOutput* output : m_outputs.all()) {
      const OutputNameMatch match = outputNameMatch(output->identity(), name);
      if (match == OutputNameMatch::Connector) {
        return output;
      }
      if (match != OutputNameMatch::None) {
        ambiguous = described != nullptr;
        described = output;
      }
    }
    if (ambiguous) {
      return std::unexpected("output descriptor is ambiguous: " + std::string(name));
    }
    if (described == nullptr) {
      return std::unexpected("unknown output: " + std::string(name));
    }
    return described;
  }

  std::expected<DesktopOutput*, std::string>
  ActionTargets::outputTowards(wlr_direction direction, DesktopOutput* reference) const {
    if (reference == nullptr) {
      return std::unexpected(std::string("no outputs"));
    }
    struct Side {
      OutputDirection direction;
      const char* name;
    };
    const Side side = direction == WLR_DIRECTION_LEFT ? Side{OutputDirection::Left, "left"}
        : direction == WLR_DIRECTION_RIGHT            ? Side{OutputDirection::Right, "right"}
        : direction == WLR_DIRECTION_UP               ? Side{OutputDirection::Up, "above"}
                                                      : Side{OutputDirection::Down, "below"};
    const PlacedOutputs placed = placedOutputs(m_outputs, reference);
    std::optional<size_t> adjacent;
    if (placed.reference) {
      // Several outputs can lie that way; the pointer picks the nearest while it is on `reference`.
      double x = m_pointer.x;
      double y = m_pointer.y;
      if (reference != m_outputs.preferred()) {
        const OutputBox& box = placed.boxes[*placed.reference];
        x = box.x + box.width / 2.0;
        y = box.y + box.height / 2.0;
      }
      adjacent = adjacentOutputIndex(placed.boxes, *placed.reference, side.direction, x, y);
    }
    if (!adjacent) {
      return std::unexpected(std::string("no output to the ") + side.name);
    }
    return placed.outputs[*adjacent];
  }

  std::expected<DesktopOutput*, std::string> ActionTargets::outputAfter(int step, DesktopOutput* reference) const {
    if (reference == nullptr) {
      return std::unexpected(std::string("no outputs"));
    }
    const PlacedOutputs placed = placedOutputs(m_outputs, reference);
    const auto next = placed.reference ? cyclicOutputIndex(placed.boxes, *placed.reference, step) : std::nullopt;
    if (!next) {
      return std::unexpected(std::string("no other output"));
    }
    return placed.outputs[*next];
  }

  std::expected<std::string_view, std::string> ActionTargets::scratchpad(const Keybind& bind) const {
    const auto* arg = payloadIf<ScratchpadArg>(bind);
    if (arg == nullptr) {
      return std::unexpected(std::string("scratchpad action carries no scratchpad selector"));
    }
    if (arg->name.empty() && !config().scratchpads.empty()) {
      return std::unexpected(std::string("scratchpad name required"));
    }
    const std::string_view name = arg->name.empty() ? kImplicitScratchpad : std::string_view(arg->name);
    if (m_desktop.scratchpads.pads().find(name) == nullptr) {
      return std::unexpected("unknown scratchpad: " + std::string(name));
    }
    return name;
  }

} // namespace umbriel
