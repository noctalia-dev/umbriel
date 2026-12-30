#include "workspace/workspace_inventory.h"

#include "config/resolve_layout.h"
#include "config/resolve_workspaces.h"
#include "config/store.h"
#include "core/state_events.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_protocol.h"

#include <algorithm>
#include <cassert>
#include <format>
#include <utility>

namespace umbriel {

  namespace {
    WorkspaceDeclaration declarationOf(const DeclaredWorkspace& declared) {
      return {
          .origin = WorkspaceOrigin::Declared,
          .persistent = declared.persistent,
          .homeOutput = declared.homeOutput,
          .order = declared.order,
      };
    }

    // A numeric name sorts by its number.
    WorkspaceDeclaration runtimeDeclaration(std::string_view name) {
      std::optional<int> order;
      if (const auto index = workspaceSelectorIndex(name)) {
        order = static_cast<int>(*index);
      }
      return {.origin = WorkspaceOrigin::RuntimeNamed, .homeOutput = {}, .order = order};
    }
  } // namespace

  void WorkspaceHistory::record(Workspace* workspace) {
    if (workspace == nullptr || workspace == m_entry.current) {
      return;
    }
    m_entry = {.current = workspace, .last = m_entry.current};
  }

  void WorkspaceHistory::endBrowse() {
    if (m_browseStart) {
      m_entry = *m_browseStart;
      m_browseStart.reset();
    }
  }

  void WorkspaceHistory::forget(const Workspace* workspace) {
    const auto clear = [workspace](Entry& entry) {
      if (entry.current == workspace) {
        entry.current = nullptr;
      }
      if (entry.last == workspace) {
        entry.last = nullptr;
      }
    };
    clear(m_entry);
    if (m_browseStart) {
      clear(*m_browseStart);
    }
  }

  WorkspaceInventory::WorkspaceInventory(
      WorkspaceContext context, const WorkspaceProtocol& protocol, WorkspaceDisplacement& displacement,
      std::function<DesktopOutput*()> focusedOutput
  )
      : m_context(std::move(context)), m_outputs(m_context.scene.outputs), m_protocol(protocol),
        m_displacement(displacement), m_focusedOutput(std::move(focusedOutput)) {}

  WorkspaceInventory::~WorkspaceInventory() = default;

  WorkspaceGroup* WorkspaceInventory::groupOn(const DesktopOutput* output) const {
    const auto it = std::ranges::find_if(m_groups, [output](const auto& group) { return group->output() == output; });
    return it != m_groups.end() ? it->get() : nullptr;
  }

  Workspace* WorkspaceInventory::active() const {
    const WorkspaceGroup* group = groupOn(m_outputs.preferred());
    return group != nullptr ? group->active() : nullptr;
  }

  void WorkspaceInventory::addGroup(DesktopOutput& output) {
    m_groups.push_back(std::make_unique<WorkspaceGroup>(m_context, m_protocol, output));
  }

  void WorkspaceInventory::removeGroup(const DesktopOutput& output) {
    const auto it = std::ranges::find_if(m_groups, [&output](const auto& group) { return group->output() == &output; });
    if (it == m_groups.end()) {
      return;
    }
    // Out of the list first: its workspaces' destructors look groups up.
    const std::unique_ptr<WorkspaceGroup> group = std::move(*it);
    m_groups.erase(it);
  }

  DesktopOutput* WorkspaceInventory::outputWithRoom(DesktopOutput* preferred) const {
    const auto hasRoom = [this](const DesktopOutput* output) {
      return output->wlr()->enabled && groupOn(output) != nullptr && groupOn(output)->hasCapacity();
    };
    if (preferred != nullptr && hasRoom(preferred)) {
      return preferred;
    }
    const auto it = std::ranges::find_if(m_outputs.all(), [&hasRoom](const auto& output) { return hasRoom(output); });
    return it != m_outputs.all().end() ? *it : nullptr;
  }

  void WorkspaceInventory::park(std::unique_ptr<Workspace> workspace) { m_parked.push_back(std::move(workspace)); }

  bool WorkspaceInventory::transfer(
      Workspace& workspace, WorkspaceGroup& destination, WorkspaceTransfer transfer, std::string* error
  ) {
    if (workspace.group() == nullptr || !workspace.group()->transferTo(workspace, destination, transfer, error)) {
      return false;
    }
    // The move can have made room where a displaced window belongs.
    m_displacement.scheduleRestore();
    return true;
  }

  void WorkspaceInventory::clearParked() { m_parked.clear(); }

  Workspace* WorkspaceInventory::attachParked(Workspace& workspace, WorkspaceGroup& group, bool home) {
    const auto it =
        std::ranges::find_if(m_parked, [&workspace](const auto& entry) { return entry.get() == &workspace; });
    assert(it != m_parked.end());
    if (!group.canAdopt()) {
      return nullptr;
    }
    // Out of the list first: adoption reconciles the group, which reattaches whatever is still parked.
    auto owned = std::move(*it);
    m_parked.erase(it);
    if (home) {
      owned->home().clearDisplacedFrom();
    }
    return group.adoptWorkspace(std::move(owned));
  }

  // A homed workspace resolves layout against its home output, matched by name while absent, so one materialized on a
  // fallback does not keep the fallback's layout after returning home.
  OutputIdentity WorkspaceInventory::layoutIdentity(const std::string& homeOutput, const DesktopOutput* current) const {
    if (homeOutput.empty()) {
      return current != nullptr ? current->identity() : OutputIdentity{};
    }
    if (const DesktopOutput* home = m_outputs.named(homeOutput)) {
      return home->identity();
    }
    return {.connector = homeOutput, .make = {}, .model = {}, .serial = {}};
  }

  WorkspaceHandle WorkspaceInventory::newHandle() { return m_protocol.createHandle(std::format("ws-{}", m_nextId++)); }

  int WorkspaceInventory::lowestFreeNumber() const {
    int number = 1;
    while (nameClaimed(std::to_string(number))) {
      ++number;
    }
    return number;
  }

  Workspace* WorkspaceInventory::findByName(std::string_view name) const {
    // Every live group claims its names, including one on a powered-off output: DPMS keeps its inventory.
    for (DesktopOutput* output : m_outputs.all()) {
      if (groupOn(output) == nullptr) {
        continue;
      }
      WorkspaceGroup* group = groupOn(output);
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (workspace->named() && workspace->name() == name) {
          return workspace;
        }
      }
    }
    for (const auto& workspace : m_parked) {
      if (workspace->named() && workspace->name() == name) {
        return workspace.get();
      }
    }
    return nullptr;
  }

  bool WorkspaceInventory::nameClaimed(std::string_view name) const {
    if (findByName(name) != nullptr) {
      return true;
    }
    return findDeclaredWorkspace(config(), name).has_value();
  }

  std::expected<WorkspaceInventory::CreatePlan, std::string>
  WorkspaceInventory::planCreation(std::string_view name, bool allowUndeclared, DesktopOutput* fallback) const {
    if (const auto declared = findDeclaredWorkspace(config(), name)) {
      DesktopOutput* target = nullptr;
      if (!declared->homeOutput.empty()) {
        if (DesktopOutput* home = m_outputs.named(declared->homeOutput);
            home != nullptr && groupOn(home) != nullptr && groupOn(home)->hasCapacity()) {
          target = home;
        }
      }
      if (target == nullptr) {
        target = outputWithRoom(fallback);
      }
      if (target == nullptr) {
        return std::unexpected("output workspace limit reached");
      }
      return CreatePlan{
          .name = declared->name,
          .declaration = declarationOf(*declared),
          .targetOutput = target,
      };
    }
    if (!allowUndeclared) {
      return std::unexpected("unknown workspace: " + std::string(name));
    }
    DesktopOutput* target = outputWithRoom(fallback);
    if (target == nullptr) {
      return std::unexpected("output workspace limit reached");
    }
    return CreatePlan{
        .name = std::string(name),
        .declaration = runtimeDeclaration(name),
        .targetOutput = target,
    };
  }

  std::expected<Workspace*, std::string> WorkspaceInventory::materialize(const CreatePlan& plan) {
    if (Workspace* existing = findByName(plan.name)) {
      if (!existing->attached() && plan.targetOutput != nullptr && groupOn(plan.targetOutput) != nullptr) {
        Workspace* adopted = attachParked(*existing, *groupOn(plan.targetOutput), false);
        if (adopted == nullptr) {
          return std::unexpected("output workspace limit reached");
        }
        return adopted;
      }
      return existing;
    }
    if (plan.targetOutput == nullptr || groupOn(plan.targetOutput) == nullptr) {
      return std::unexpected("no output available for workspace: " + plan.name);
    }
    std::string error;
    Workspace* created = groupOn(plan.targetOutput)->createNamedWorkspace(plan.name, plan.declaration, &error);
    if (created == nullptr) {
      return std::unexpected(error.empty() ? "failed to create workspace: " + plan.name : error);
    }
    if (!plan.declaration.homeOutput.empty()
        && outputNameMatch(plan.targetOutput->identity(), plan.declaration.homeOutput) == OutputNameMatch::None) {
      created->home().setDisplacedFrom(
          OutputIdentity{.connector = plan.declaration.homeOutput, .make = {}, .model = {}, .serial = {}}
      );
    }
    return created;
  }

  void WorkspaceInventory::reconcileDeclared() {
    const std::vector<DeclaredWorkspace> declared = resolveDeclaredWorkspaces(config());
    const auto findDecl = [&declared](std::string_view name) -> const DeclaredWorkspace* {
      const auto it =
          std::ranges::find_if(declared, [name](const DeclaredWorkspace& entry) { return entry.name == name; });
      return it != declared.end() ? &*it : nullptr;
    };
    // 1. Update or demote existing declared workspaces across all groups and unattached storage.
    const auto updateExisting = [&](Workspace* workspace) {
      if (!workspace->named()) {
        return;
      }
      if (const DeclaredWorkspace* decl = findDecl(workspace->name())) {
        workspace->updateDeclaration(declarationOf(*decl));
      } else if (workspace->origin() == WorkspaceOrigin::Declared) {
        workspace->updateDeclaration(runtimeDeclaration(workspace->name()));
      }
    };
    for (DesktopOutput* output : m_outputs.all()) {
      if (WorkspaceGroup* group = groupOn(output)) {
        for (size_t i = 0; i < group->workspaceCount(); ++i) {
          updateExisting(group->workspaceAt(i));
        }
      }
    }
    for (const auto& workspace : m_parked) {
      updateExisting(workspace.get());
    }

    // 2. Reattach unattached workspaces whose home (or any fallback output) is now available.
    reattachParked();

    // 3. Return hotplug-displaced attached named workspaces whose original output is back online.
    // Names, not pointers: a transfer can prune an emptied ephemeral workspace that is also waiting to return.
    std::vector<std::pair<std::string, DesktopOutput*>> toReturn;
    for (DesktopOutput* output : m_outputs.all()) {
      if (!output->wlr()->enabled || groupOn(output) == nullptr) {
        continue;
      }
      WorkspaceGroup* group = groupOn(output);
      for (size_t i = 0; i < group->workspaceCount(); ++i) {
        Workspace* ws = group->workspaceAt(i);
        if (!ws->named() || !ws->home().displacedFrom()) {
          continue;
        }
        DesktopOutput* home = nullptr;
        for (DesktopOutput* candidate : m_outputs.all()) {
          if (candidate != output
              && candidate->wlr()->enabled
              && groupOn(candidate) != nullptr
              && groupOn(candidate)->hasCapacity()
              && ((!ws->home().displacedFrom()->serial.empty()
                   && candidate->identity().serial == ws->home().displacedFrom()->serial
                   && candidate->identity().make == ws->home().displacedFrom()->make
                   && candidate->identity().model == ws->home().displacedFrom()->model)
                  || outputNameMatch(candidate->identity(), ws->home().displacedFrom()->connector)
                      != OutputNameMatch::None)) {
            home = candidate;
            break;
          }
        }
        if (home != nullptr) {
          toReturn.emplace_back(ws->name(), home);
        }
      }
    }
    for (const auto& [name, home] : toReturn) {
      Workspace* ws = findByName(name);
      if (ws != nullptr && ws->group() != nullptr && groupOn(home) != nullptr && ws->group() != groupOn(home)) {
        transfer(*ws, *groupOn(home), WorkspaceTransfer::Return);
      }
    }

    // 4. Materialize persistent declared workspaces that do not exist yet.
    for (const DeclaredWorkspace& decl : declared) {
      if (!decl.persistent || findByName(decl.name) != nullptr) {
        continue;
      }
      DesktopOutput* target = nullptr;
      bool displaced = false;
      if (!decl.homeOutput.empty()) {
        if (DesktopOutput* home = m_outputs.named(decl.homeOutput); home != nullptr
            && groupOn(home) != nullptr
            && (groupOn(home)->hasCapacity() || groupOn(home)->reclaimEmptyAnonymousForCapacity())) {
          target = home;
        } else {
          target = outputWithRoom(m_focusedOutput());
          displaced = true;
        }
      } else {
        target = outputWithRoom(m_focusedOutput());
      }
      if (target != nullptr && groupOn(target) != nullptr) {
        Workspace* created = groupOn(target)->createNamedWorkspace(decl.name, declarationOf(decl));
        if (created != nullptr && displaced) {
          created->home().setDisplacedFrom(
              OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}}
          );
        }
      } else {
        // No enabled output with capacity: keep live in unattached storage until an output arrives.
        ResolvedLayoutConfig layout =
            resolveWorkspaceLayout(config(), layoutIdentity(decl.homeOutput, nullptr), decl.name, 0);
        auto ws = std::make_unique<Workspace>(
            m_context, newHandle(), ResolvedWorkspace{decl.name, true, std::move(layout)}, declarationOf(decl)
        );
        if (!decl.homeOutput.empty()) {
          ws->home().setDisplacedFrom(
              OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}}
          );
        }
        park(std::move(ws));
        m_context.session.events.changed(StateEvent::Workspaces);
      }
    }

    // 5. Prune empty ephemeral unattached workspaces and reconcile all groups.
    std::erase_if(m_parked, [](const std::unique_ptr<Workspace>& ws) {
      return !ws->persistent() && !ws->hasViews() && !ws->launchReserved();
    });
    reconcileDynamic();
  }

  void WorkspaceInventory::reattachParked() {
    if (m_parked.empty()) {
      return;
    }
    const auto canReceive = [this](DesktopOutput* output) {
      return output != nullptr
          && output->desktopEnabled()
          && output->wlr()->enabled
          && groupOn(output) != nullptr
          && (groupOn(output)->hasCapacity() || groupOn(output)->reclaimEmptyAnonymousForCapacity());
    };
    const auto pickFallback = [this, &canReceive] -> DesktopOutput* {
      if (DesktopOutput* focused = m_focusedOutput(); canReceive(focused)) {
        return focused;
      }
      for (DesktopOutput* output : m_outputs.all()) {
        if (canReceive(output)) {
          return output;
        }
      }
      return nullptr;
    };
    for (size_t i = 0; i < m_parked.size();) {
      Workspace* ws = m_parked[i].get();
      DesktopOutput* target = nullptr;
      bool reachedHome = false;
      if (ws->home().displacedFrom()) {
        for (DesktopOutput* output : m_outputs.all()) {
          if (outputNameMatch(output->identity(), ws->home().displacedFrom()->connector) != OutputNameMatch::None
              && canReceive(output)) {
            target = output;
            reachedHome = true;
            break;
          }
        }
      }
      if (target == nullptr && !ws->homeOutput().empty()) {
        if (DesktopOutput* home = m_outputs.named(ws->homeOutput()); canReceive(home)) {
          target = home;
          reachedHome = true;
        }
      }
      if (target == nullptr) {
        target = pickFallback();
      }
      // Attaching reconciles the group, which can reattach further entries, so only a kept entry advances the index.
      if (target == nullptr || attachParked(*ws, *groupOn(target), reachedHome) == nullptr) {
        ++i;
      }
    }
  }

  bool WorkspaceInventory::returnHome(Workspace& workspace, std::string* error) {
    const auto reject = [error](std::string message) {
      if (error != nullptr) {
        *error = std::move(message);
      }
      return false;
    };
    if (workspace.homeOutput().empty()) {
      return reject("workspace has no home_output: " + workspace.name());
    }
    DesktopOutput* home = m_outputs.named(workspace.homeOutput());
    if (home == nullptr || groupOn(home) == nullptr) {
      return reject("home output is unavailable: " + workspace.homeOutput());
    }
    if (workspace.group() == groupOn(home)) {
      workspace.home().clearDisplacedFrom();
      for (View* view : workspace.allViews()) {
        view->refreshCaptureProtection();
      }
      return true;
    }
    if (!workspace.attached()) {
      if (attachParked(workspace, *groupOn(home), true) == nullptr) {
        return reject("output workspace limit reached");
      }
      return true;
    }
    return transfer(workspace, *groupOn(home), WorkspaceTransfer::Move, error);
  }

  size_t WorkspaceInventory::returnAllHome(std::string* error) {
    // Collect names, not pointers: each return can prune an emptied fallback or ephemeral workspace elsewhere.
    std::vector<std::string> away;
    for (DesktopOutput* output : m_outputs.all()) {
      if (!output->wlr()->enabled || groupOn(output) == nullptr) {
        continue;
      }
      WorkspaceGroup* group = groupOn(output);
      for (size_t i = 0; i < group->workspaceCount(); ++i) {
        Workspace* ws = group->workspaceAt(i);
        if (!ws->homeOutput().empty()) {
          if (DesktopOutput* home = m_outputs.named(ws->homeOutput());
              home != nullptr && groupOn(home) != nullptr && groupOn(home) != group) {
            away.push_back(ws->name());
          }
        }
      }
    }
    for (const auto& ws : m_parked) {
      if (!ws->homeOutput().empty() && m_outputs.named(ws->homeOutput()) != nullptr) {
        away.push_back(ws->name());
      }
    }
    size_t moved = 0;
    for (const std::string& name : away) {
      if (Workspace* ws = findByName(name); ws != nullptr && returnHome(*ws, error)) {
        ++moved;
      }
    }
    return moved;
  }

  void WorkspaceInventory::reconcileDynamic() {
    for (DesktopOutput* output : m_outputs.all()) {
      if (WorkspaceGroup* group = groupOn(output)) {
        group->reconcileDynamic();
      }
    }
  }

  void WorkspaceInventory::recordFocused(Workspace* workspace) {
    if (workspace != nullptr && !workspace->scratchpad()) {
      m_history.record(workspace);
    }
  }

  void WorkspaceInventory::syncFocused() {
    if (DesktopOutput* output = m_outputs.preferred(); output != nullptr && groupOn(output) != nullptr) {
      recordFocused(groupOn(output)->active());
    }
  }

  void WorkspaceInventory::beginBrowse() {
    if (m_history.browsing()) {
      return;
    }
    syncFocused();
    m_history.beginBrowse();
    for (DesktopOutput* output : m_outputs.all()) {
      if (WorkspaceGroup* group = groupOn(output)) {
        group->beginBrowse();
      }
    }
  }

  void WorkspaceInventory::endBrowse(Workspace* landed) {
    if (!m_history.browsing()) {
      return;
    }
    m_history.endBrowse();
    recordFocused(landed);
    for (DesktopOutput* output : m_outputs.all()) {
      if (WorkspaceGroup* group = groupOn(output)) {
        group->endBrowse();
      }
    }
    m_context.session.events.changed(StateEvent::Workspaces);
  }

} // namespace umbriel
