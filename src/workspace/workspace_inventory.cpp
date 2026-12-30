#include "workspace/workspace_inventory.h"

#include "config/store.h"
#include "output/output.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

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

  WorkspaceInventory::WorkspaceInventory(const std::vector<std::unique_ptr<Output>>& outputs, Hooks hooks)
      : m_outputs(outputs), m_hooks(std::move(hooks)) {}

  WorkspaceInventory::~WorkspaceInventory() = default;

  Output* WorkspaceInventory::outputWithRoom(Output* preferred) const {
    const auto hasRoom = [](const Output* output) {
      return output->wlr()->enabled && output->workspaceGroup() != nullptr && output->workspaceGroup()->hasCapacity();
    };
    if (preferred != nullptr && hasRoom(preferred)) {
      return preferred;
    }
    const auto it = std::ranges::find_if(m_outputs, [&hasRoom](const auto& output) { return hasRoom(output.get()); });
    return it != m_outputs.end() ? it->get() : nullptr;
  }

  void WorkspaceInventory::park(std::unique_ptr<Workspace> workspace) { m_parked.push_back(std::move(workspace)); }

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
      owned->clearDisplacedFrom();
    }
    return group.adoptWorkspace(std::move(owned));
  }

  // A homed workspace resolves layout against its home output, matched by name while absent, so one materialized on a
  // fallback does not keep the fallback's layout after returning home.
  OutputIdentity WorkspaceInventory::layoutIdentity(const std::string& homeOutput, const Output* current) const {
    if (homeOutput.empty()) {
      return current != nullptr ? current->identity() : OutputIdentity{};
    }
    if (const Output* home = findEnabledOutput(m_outputs, homeOutput)) {
      return home->identity();
    }
    return {.connector = homeOutput, .make = {}, .model = {}, .serial = {}};
  }

  std::string WorkspaceInventory::nextId() { return std::format("ws-{}", m_nextId++); }

  int WorkspaceInventory::lowestFreeNumber() const {
    int number = 1;
    while (nameClaimed(std::to_string(number))) {
      ++number;
    }
    return number;
  }

  Workspace* WorkspaceInventory::findByName(std::string_view name) const {
    // Every live group claims its names, including one on a powered-off output: DPMS keeps its inventory.
    for (const auto& output : m_outputs) {
      if (output->workspaceGroup() == nullptr) {
        continue;
      }
      WorkspaceGroup* group = output->workspaceGroup();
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
  WorkspaceInventory::planCreation(std::string_view name, bool allowUndeclared, Output* fallback) const {
    if (const auto declared = findDeclaredWorkspace(config(), name)) {
      Output* target = nullptr;
      if (!declared->homeOutput.empty()) {
        if (Output* home = findEnabledOutput(m_outputs, declared->homeOutput);
            home != nullptr && home->workspaceGroup() != nullptr && home->workspaceGroup()->hasCapacity()) {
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
    Output* target = outputWithRoom(fallback);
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
      if (!existing->attached() && plan.targetOutput != nullptr && plan.targetOutput->workspaceGroup() != nullptr) {
        Workspace* adopted = attachParked(*existing, *plan.targetOutput->workspaceGroup(), false);
        if (adopted == nullptr) {
          return std::unexpected("output workspace limit reached");
        }
        return adopted;
      }
      return existing;
    }
    if (plan.targetOutput == nullptr || plan.targetOutput->workspaceGroup() == nullptr) {
      return std::unexpected("no output available for workspace: " + plan.name);
    }
    std::string error;
    Workspace* created = plan.targetOutput->workspaceGroup()->createNamedWorkspace(plan.name, plan.declaration, &error);
    if (created == nullptr) {
      return std::unexpected(error.empty() ? "failed to create workspace: " + plan.name : error);
    }
    if (!plan.declaration.homeOutput.empty()
        && outputNameMatch(plan.targetOutput->identity(), plan.declaration.homeOutput) == OutputNameMatch::None) {
      created->setDisplacedFrom(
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
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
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
    std::vector<std::pair<std::string, Output*>> toReturn;
    for (const auto& output : m_outputs) {
      if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
        continue;
      }
      WorkspaceGroup* group = output->workspaceGroup();
      for (size_t i = 0; i < group->workspaceCount(); ++i) {
        Workspace* ws = group->workspaceAt(i);
        if (!ws->named() || !ws->displacedFrom()) {
          continue;
        }
        Output* home = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != output.get()
              && candidate->wlr()->enabled
              && candidate->workspaceGroup() != nullptr
              && candidate->workspaceGroup()->hasCapacity()
              && ((!ws->displacedFrom()->serial.empty()
                   && candidate->identity().serial == ws->displacedFrom()->serial
                   && candidate->identity().make == ws->displacedFrom()->make
                   && candidate->identity().model == ws->displacedFrom()->model)
                  || outputNameMatch(candidate->identity(), ws->displacedFrom()->connector) != OutputNameMatch::None)) {
            home = candidate.get();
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
      if (ws != nullptr
          && ws->group() != nullptr
          && home->workspaceGroup() != nullptr
          && ws->group() != home->workspaceGroup()) {
        ws->group()->transferTo(*ws, *home->workspaceGroup(), nullptr, true, false);
      }
    }

    // 4. Materialize persistent declared workspaces that do not exist yet.
    for (const DeclaredWorkspace& decl : declared) {
      if (!decl.persistent || findByName(decl.name) != nullptr) {
        continue;
      }
      Output* target = nullptr;
      bool displaced = false;
      if (!decl.homeOutput.empty()) {
        if (Output* home = findEnabledOutput(m_outputs, decl.homeOutput); home != nullptr
            && home->workspaceGroup() != nullptr
            && (home->workspaceGroup()->hasCapacity() || home->workspaceGroup()->reclaimEmptyAnonymousForCapacity())) {
          target = home;
        } else {
          target = outputWithRoom(m_hooks.focusedOutput());
          displaced = true;
        }
      } else {
        target = outputWithRoom(m_hooks.focusedOutput());
      }
      if (target != nullptr && target->workspaceGroup() != nullptr) {
        Workspace* created = target->workspaceGroup()->createNamedWorkspace(decl.name, declarationOf(decl));
        if (created != nullptr && displaced) {
          created->setDisplacedFrom(
              OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}}
          );
        }
      } else {
        // No enabled output with capacity: keep live in unattached storage until an output arrives.
        ResolvedLayoutConfig layout =
            resolveWorkspaceLayout(config(), layoutIdentity(decl.homeOutput, nullptr), decl.name, 0);
        auto ws = m_hooks.createParked(nextId(), {decl.name, true, std::move(layout)}, declarationOf(decl));
        if (!decl.homeOutput.empty()) {
          ws->setDisplacedFrom(OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}});
        }
        park(std::move(ws));
        m_hooks.changed();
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
    const auto canReceive = [](Output* output) {
      return output != nullptr
          && output->desktopEnabled()
          && output->wlr()->enabled
          && output->workspaceGroup() != nullptr
          && (output->workspaceGroup()->hasCapacity() || output->workspaceGroup()->reclaimEmptyAnonymousForCapacity());
    };
    const auto pickFallback = [this, &canReceive] -> Output* {
      if (Output* focused = m_hooks.focusedOutput(); canReceive(focused)) {
        return focused;
      }
      for (const auto& output : m_outputs) {
        if (canReceive(output.get())) {
          return output.get();
        }
      }
      return nullptr;
    };
    for (size_t i = 0; i < m_parked.size();) {
      Workspace* ws = m_parked[i].get();
      Output* target = nullptr;
      bool reachedHome = false;
      if (ws->displacedFrom()) {
        for (const auto& output : m_outputs) {
          if (outputNameMatch(output->identity(), ws->displacedFrom()->connector) != OutputNameMatch::None
              && canReceive(output.get())) {
            target = output.get();
            reachedHome = true;
            break;
          }
        }
      }
      if (target == nullptr && !ws->homeOutput().empty()) {
        if (Output* home = findEnabledOutput(m_outputs, ws->homeOutput()); canReceive(home)) {
          target = home;
          reachedHome = true;
        }
      }
      if (target == nullptr) {
        target = pickFallback();
      }
      // Attaching reconciles the group, which can reattach further entries, so only a kept entry advances the index.
      if (target == nullptr || attachParked(*ws, *target->workspaceGroup(), reachedHome) == nullptr) {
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
    Output* home = findEnabledOutput(m_outputs, workspace.homeOutput());
    if (home == nullptr || home->workspaceGroup() == nullptr) {
      return reject("home output is unavailable: " + workspace.homeOutput());
    }
    if (workspace.group() == home->workspaceGroup()) {
      workspace.clearDisplacedFrom();
      for (View* view : workspace.allViews()) {
        view->refreshCaptureProtection();
      }
      return true;
    }
    if (!workspace.attached()) {
      if (attachParked(workspace, *home->workspaceGroup(), true) == nullptr) {
        return reject("output workspace limit reached");
      }
      return true;
    }
    return workspace.group()->transferTo(workspace, *home->workspaceGroup(), error, true);
  }

  size_t WorkspaceInventory::returnAllHome(std::string* error) {
    // Collect names, not pointers: each return can prune an emptied fallback or ephemeral workspace elsewhere.
    std::vector<std::string> away;
    for (const auto& output : m_outputs) {
      if (!output->wlr()->enabled || output->workspaceGroup() == nullptr) {
        continue;
      }
      WorkspaceGroup* group = output->workspaceGroup();
      for (size_t i = 0; i < group->workspaceCount(); ++i) {
        Workspace* ws = group->workspaceAt(i);
        if (!ws->homeOutput().empty()) {
          if (Output* home = findEnabledOutput(m_outputs, ws->homeOutput());
              home != nullptr && home->workspaceGroup() != nullptr && home->workspaceGroup() != group) {
            away.push_back(ws->name());
          }
        }
      }
    }
    for (const auto& ws : m_parked) {
      if (!ws->homeOutput().empty() && findEnabledOutput(m_outputs, ws->homeOutput()) != nullptr) {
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
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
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
    if (Output* output = m_hooks.preferredOutput(); output != nullptr && output->workspaceGroup() != nullptr) {
      recordFocused(output->workspaceGroup()->active());
    }
  }

  void WorkspaceInventory::beginBrowse() {
    if (m_history.browsing()) {
      return;
    }
    syncFocused();
    m_history.beginBrowse();
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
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
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->endBrowse();
      }
    }
    m_hooks.changed();
  }

} // namespace umbriel
