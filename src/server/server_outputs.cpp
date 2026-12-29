#include "config/resolve.h"
#include "config/store.h"
#include "core/dirty.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/greeter_layout.h"
#include "output/identity.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/hint_rect.h"
#include "server/ipc.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cstdlib>
#include <span>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    bool outputStateMatchesCurrentBackend(const wlr_output_state& state, const wlr_output& output) {
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED) {
          if (state.mode != output.current_mode) {
            return false;
          }
        } else if (
            output.current_mode != nullptr
            || state.custom_mode.width != output.width
            || state.custom_mode.height != output.height
            || state.custom_mode.refresh != output.refresh
        ) {
          return false;
        }
      }
      if ((state.committed & WLR_OUTPUT_STATE_SCALE) != 0
          && wl_fixed_from_double(state.scale) != wl_fixed_from_double(output.scale)) {
        return false;
      }
      if ((state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 && state.transform != output.transform) {
        return false;
      }
      const bool adaptiveSyncEnabled = output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      return (state.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED) == 0
          || state.adaptive_sync_enabled == adaptiveSyncEnabled;
    }

    // The size a virtual output gets without a requested mode: what the backend gives the ones from
    // WLR_HEADLESS_OUTPUTS.
    constexpr unsigned int kHeadlessWidth = 1280;
    constexpr unsigned int kHeadlessHeight = 720;

    wlr_backend* headlessBackend(wlr_backend* backend) {
      if (backend == nullptr || wlr_backend_is_headless(backend)) {
        return backend;
      }
      if (!wlr_backend_is_multi(backend)) {
        return nullptr;
      }
      wlr_backend* headless = nullptr;
      wlr_multi_for_each_backend(
          backend,
          [](wlr_backend* candidate, void* data) {
            if (wlr_backend_is_headless(candidate)) {
              *static_cast<wlr_backend**>(data) = candidate;
            }
          },
          &headless
      );
      return headless;
    }
  } // namespace

  std::string
  Server::createHeadlessOutput(const std::string& name, std::optional<OutputMode> mode, std::string* error) {
    if (!validVirtualOutputName(name)) {
      *error = "invalid output name: " + name + " (use letters, digits, '-', '_' and '.')";
      return {};
    }
    wlr_backend* headless = headlessBackend(m_backend);
    if (headless == nullptr) {
      *error = "no headless backend in this session";
      return {};
    }
    for (const auto& output : m_outputs) {
      if (outputNameMatch(output->identity(), name) != OutputNameMatch::None) {
        *error = "output already exists: " + name;
        return {};
      }
    }
    for (const auto& dark : m_darkOutputs) {
      if (dark->output != nullptr && outputNamesEqual(dark->connector, name)) {
        *error = "output already exists: " + name;
        return {};
      }
    }
    const unsigned int width = mode.has_value() ? static_cast<unsigned int>(mode->width) : kHeadlessWidth;
    const unsigned int height = mode.has_value() ? static_cast<unsigned int>(mode->height) : kHeadlessHeight;
    m_pendingOutputName = name;
    wlr_output* output = wlr_headless_add_output(headless, width, height);
    m_pendingOutputName.clear();
    if (output == nullptr) {
      *error = "failed to create a headless output";
      return {};
    }
    if (mode.has_value()) {
      // add_output only sets the size. This also supplies the requested refresh, which paces frames, and wins over
      // the mode an output section applied while the output came up.
      if (Output* created = outputFromWlr(output)) {
        created->applyMode(mode->width, mode->height, mode->refreshMHz);
      }
    }
    return output->name != nullptr ? output->name : "";
  }

  bool Server::destroyOutput(const std::string& name, std::string* error) {
    for (const auto& output : m_outputs) {
      if (output->wlr()->name != nullptr && name == output->wlr()->name) {
        // A destroyed DRM or nested output does not come back until the monitor is reconnected.
        if (!wlr_output_is_headless(output->wlr())) {
          *error = "not a virtual output: " + name;
          return false;
        }
        wlr_output_destroy(output->wlr());
        return true;
      }
    }
    for (const auto& dark : m_darkOutputs) {
      if (dark->output != nullptr && dark->connector == name && wlr_output_is_headless(dark->output)) {
        wlr_output_destroy(dark->output);
        return true;
      }
    }
    *error = "unknown output: " + name;
    return false;
  }

  void Server::arrangeLayers(wlr_output* output) {
    if (Output* out = outputFromWlr(output)) {
      out->markDirty(Dirty::LayerArrange);
    }
  }

  void Server::refreshSurfaceScales() {
    for (const auto& view : m_registry.all()) {
      view->notifyOutputScale();
    }
    for (const auto& layer : m_layerSurfaces) {
      layer->notifyOutputScale();
    }
  }

  void Server::refreshOutputPolicies() {
    for (const auto& output : m_outputs) {
      output->updateVrr();
      output->updateHdr();
    }
  }

  wlr_output* Server::preferredOutput() const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, m_cursor->wlr()->x, m_cursor->wlr()->y);
    if (output != nullptr && output->enabled) {
      return output;
    }
    // Protocol-disabled outputs leave the layout, while DPMS-off outputs stay
    // mapped. Neither is a live focus, placement, or restoration target.
    for (const auto& entry : m_outputs) {
      if (entry->wlr()->enabled) {
        return entry->wlr();
      }
    }
    return nullptr;
  }

  Output* Server::outputFromWlr(wlr_output* output) const {
    if (output == nullptr) {
      return nullptr;
    }
    if (output->data != nullptr) {
      return static_cast<Output*>(output->data);
    }
    for (const auto& entry : m_outputs) {
      if (entry->wlr() == output) {
        return entry.get();
      }
    }
    return nullptr;
  }

  Output* Server::outputFromName(const std::string& name) const {
    for (const auto& entry : m_outputs) {
      // Disabled outputs are off the desktop: rules and keybinds must not be
      // able to address them, or windows and focus would land on a blank screen.
      if (entry->wlr()->enabled && outputNameMatch(entry->identity(), name) != OutputNameMatch::None) {
        return entry.get();
      }
    }
    return nullptr;
  }

  // A homed workspace resolves layout against its home output, matched by name while absent, so one materialized on a
  // fallback does not keep the fallback's layout after returning home.
  OutputIdentity Server::workspaceLayoutIdentity(const std::string& homeOutput, const Output* current) const {
    if (homeOutput.empty()) {
      return current != nullptr ? current->identity() : OutputIdentity{};
    }
    if (const Output* home = outputFromName(homeOutput)) {
      return home->identity();
    }
    return {.connector = homeOutput, .make = {}, .model = {}, .serial = {}};
  }

  std::string Server::nextWorkspaceId() { return std::format("ws-{}", m_nextWorkspaceId++); }

  int Server::lowestFreeWorkspaceNumber() const {
    int number = 1;
    while (isWorkspaceNameClaimed(std::to_string(number))) {
      ++number;
    }
    return number;
  }

  Workspace* Server::findWorkspaceByName(std::string_view name) const {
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
    for (const auto& workspace : m_unattachedWorkspaces) {
      if (workspace->named() && workspace->name() == name) {
        return workspace.get();
      }
    }
    return nullptr;
  }

  bool Server::isWorkspaceNameClaimed(std::string_view name) const {
    if (findWorkspaceByName(name) != nullptr) {
      return true;
    }
    return findDeclaredWorkspace(config(), name).has_value();
  }

  std::expected<Server::CreateWorkspacePlan, std::string>
  Server::planNamedWorkspaceCreation(std::string_view name, bool allowUndeclaredCreate, Output* fallbackOutput) const {
    const auto pickFallback = [this, fallbackOutput] -> Output* {
      if (fallbackOutput != nullptr
          && fallbackOutput->wlr()->enabled
          && fallbackOutput->workspaceGroup() != nullptr
          && fallbackOutput->workspaceGroup()->hasCapacity()) {
        return fallbackOutput;
      }
      for (const auto& output : m_outputs) {
        if (output->wlr()->enabled && output->workspaceGroup() != nullptr && output->workspaceGroup()->hasCapacity()) {
          return output.get();
        }
      }
      return nullptr;
    };
    if (const auto declared = findDeclaredWorkspace(config(), name)) {
      Output* target = nullptr;
      if (!declared->homeOutput.empty()) {
        if (Output* home = outputFromName(declared->homeOutput);
            home != nullptr && home->workspaceGroup() != nullptr && home->workspaceGroup()->hasCapacity()) {
          target = home;
        }
      }
      if (target == nullptr) {
        target = pickFallback();
      }
      if (target == nullptr) {
        return std::unexpected("output workspace limit reached");
      }
      return CreateWorkspacePlan{
          .name = declared->name,
          .origin = WorkspaceOrigin::Declared,
          .persistent = declared->persistent,
          .homeOutput = declared->homeOutput,
          .order = declared->order,
          .targetOutput = target,
      };
    }
    if (!allowUndeclaredCreate) {
      return std::unexpected("unknown workspace: " + std::string(name));
    }
    Output* target = pickFallback();
    if (target == nullptr) {
      return std::unexpected("output workspace limit reached");
    }
    std::optional<int> order;
    if (const auto index = workspaceSelectorIndex(name)) {
      order = static_cast<int>(*index);
    }
    return CreateWorkspacePlan{
        .name = std::string(name),
        .origin = WorkspaceOrigin::RuntimeNamed,
        .persistent = false,
        .homeOutput = {},
        .order = order,
        .targetOutput = target,
    };
  }

  std::expected<Workspace*, std::string> Server::materializeNamedWorkspace(const CreateWorkspacePlan& plan) {
    if (Workspace* existing = findWorkspaceByName(plan.name)) {
      if (!existing->attached() && plan.targetOutput != nullptr && plan.targetOutput->workspaceGroup() != nullptr) {
        const auto it = std::ranges::find_if(m_unattachedWorkspaces, [existing](const auto& entry) {
          return entry.get() == existing;
        });
        if (it != m_unattachedWorkspaces.end()) {
          auto owned = std::move(*it);
          m_unattachedWorkspaces.erase(it);
          Workspace* adopted = plan.targetOutput->workspaceGroup()->adoptWorkspace(std::move(owned), false);
          if (adopted == nullptr) {
            return std::unexpected("output workspace limit reached");
          }
          return adopted;
        }
      }
      return existing;
    }
    if (plan.targetOutput == nullptr || plan.targetOutput->workspaceGroup() == nullptr) {
      return std::unexpected("no output available for workspace: " + plan.name);
    }
    std::string error;
    Workspace* created = plan.targetOutput->workspaceGroup()->createNamedWorkspace(
        plan.name, plan.origin, plan.persistent, plan.homeOutput, plan.order, &error
    );
    if (created == nullptr) {
      return std::unexpected(error.empty() ? "failed to create workspace: " + plan.name : error);
    }
    if (!plan.homeOutput.empty()
        && outputNameMatch(plan.targetOutput->identity(), plan.homeOutput) == OutputNameMatch::None) {
      created->setDisplacedFrom(OutputIdentity{.connector = plan.homeOutput, .make = {}, .model = {}, .serial = {}});
    }
    return created;
  }

  void Server::reconcileDeclaredWorkspaces() {
    const std::vector<DeclaredWorkspace> declared = resolveDeclaredWorkspaces(config());
    const auto findDecl = [&declared](std::string_view name) -> const DeclaredWorkspace* {
      const auto it =
          std::ranges::find_if(declared, [name](const DeclaredWorkspace& entry) { return entry.name == name; });
      return it != declared.end() ? &*it : nullptr;
    };
    const auto pickFallbackOutput = [this] -> Output* {
      if (Output* focused = focusedOutput(); focused != nullptr
          && focused->wlr()->enabled
          && focused->workspaceGroup() != nullptr
          && focused->workspaceGroup()->hasCapacity()) {
        return focused;
      }
      for (const auto& output : m_outputs) {
        if (output->wlr()->enabled && output->workspaceGroup() != nullptr && output->workspaceGroup()->hasCapacity()) {
          return output.get();
        }
      }
      return nullptr;
    };

    // 1. Update or demote existing declared workspaces across all groups and unattached storage.
    const auto updateExisting = [&](Workspace* workspace) {
      if (!workspace->named()) {
        return;
      }
      if (const DeclaredWorkspace* decl = findDecl(workspace->name())) {
        workspace->updateDeclaration(WorkspaceOrigin::Declared, decl->persistent, decl->homeOutput, decl->order);
      } else if (workspace->origin() == WorkspaceOrigin::Declared) {
        std::optional<int> order;
        if (const auto index = workspaceSelectorIndex(workspace->name())) {
          order = static_cast<int>(*index);
        }
        workspace->updateDeclaration(WorkspaceOrigin::RuntimeNamed, false, {}, order);
      }
    };
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t i = 0; i < group->workspaceCount(); ++i) {
          updateExisting(group->workspaceAt(i));
        }
      }
    }
    for (const auto& workspace : m_unattachedWorkspaces) {
      updateExisting(workspace.get());
    }

    // 2. Reattach unattached workspaces whose home (or any fallback output) is now available.
    reattachUnattachedWorkspaces();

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
      Workspace* ws = findWorkspaceByName(name);
      if (ws != nullptr
          && ws->group() != nullptr
          && home->workspaceGroup() != nullptr
          && ws->group() != home->workspaceGroup()) {
        ws->group()->transferTo(*ws, *home->workspaceGroup(), nullptr, true, false);
      }
    }

    // 4. Materialize persistent declared workspaces that do not exist yet.
    for (const DeclaredWorkspace& decl : declared) {
      if (!decl.persistent || findWorkspaceByName(decl.name) != nullptr) {
        continue;
      }
      Output* target = nullptr;
      bool displaced = false;
      if (!decl.homeOutput.empty()) {
        if (Output* home = outputFromName(decl.homeOutput); home != nullptr
            && home->workspaceGroup() != nullptr
            && (home->workspaceGroup()->hasCapacity() || home->workspaceGroup()->reclaimEmptyAnonymousForCapacity())) {
          target = home;
        } else {
          target = pickFallbackOutput();
          displaced = true;
        }
      } else {
        target = pickFallbackOutput();
      }
      if (target != nullptr && target->workspaceGroup() != nullptr) {
        Workspace* created = target->workspaceGroup()->createNamedWorkspace(
            decl.name, WorkspaceOrigin::Declared, true, decl.homeOutput, decl.order
        );
        if (created != nullptr && displaced) {
          created->setDisplacedFrom(
              OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}}
          );
        }
      } else {
        // No enabled output with capacity: keep live in unattached storage until an output arrives.
        std::string id = nextWorkspaceId();
        wlr_ext_workspace_handle_v1* handle = wlr_ext_workspace_handle_v1_create(m_workspaceManager, id.c_str(), 0);
        ResolvedLayoutConfig layout =
            resolveWorkspaceLayout(config(), workspaceLayoutIdentity(decl.homeOutput, nullptr), decl.name, 0);
        auto ws = std::make_unique<Workspace>(
            *this, handle, std::move(id), decl.name, std::move(layout), WorkspaceOrigin::Declared, true,
            decl.homeOutput, decl.order
        );
        if (!decl.homeOutput.empty()) {
          ws->setDisplacedFrom(OutputIdentity{.connector = decl.homeOutput, .make = {}, .model = {}, .serial = {}});
        }
        m_unattachedWorkspaces.push_back(std::move(ws));
        scheduleIpcWorkspacesEvent();
      }
    }

    // 5. Prune empty ephemeral unattached workspaces and reconcile all groups.
    std::erase_if(m_unattachedWorkspaces, [](const std::unique_ptr<Workspace>& ws) {
      return !ws->persistent() && !ws->hasViews() && !ws->launchReserved();
    });
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->reconcileDynamic();
      }
    }
  }

  void Server::reattachUnattachedWorkspaces() {
    if (m_unattachedWorkspaces.empty()) {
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
      if (Output* focused = focusedOutput(); canReceive(focused)) {
        return focused;
      }
      for (const auto& output : m_outputs) {
        if (canReceive(output.get())) {
          return output.get();
        }
      }
      return nullptr;
    };
    for (size_t i = 0; i < m_unattachedWorkspaces.size();) {
      Workspace* ws = m_unattachedWorkspaces[i].get();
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
        if (Output* home = outputFromName(ws->homeOutput()); canReceive(home)) {
          target = home;
          reachedHome = true;
        }
      }
      if (target == nullptr) {
        target = pickFallback();
      }
      if (target != nullptr && target->workspaceGroup() != nullptr) {
        auto owned = std::move(m_unattachedWorkspaces[i]);
        m_unattachedWorkspaces.erase(m_unattachedWorkspaces.begin() + static_cast<std::ptrdiff_t>(i));
        if (reachedHome) {
          owned->clearDisplacedFrom();
        }
        target->workspaceGroup()->adoptWorkspace(std::move(owned), false);
      } else {
        ++i;
      }
    }
  }

  bool Server::returnWorkspaceHome(Workspace& workspace, std::string* error) {
    const auto reject = [error](std::string message) {
      if (error != nullptr) {
        *error = std::move(message);
      }
      return false;
    };
    if (workspace.homeOutput().empty()) {
      return reject("workspace has no home_output: " + workspace.name());
    }
    Output* home = outputFromName(workspace.homeOutput());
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
      const auto it = std::ranges::find_if(m_unattachedWorkspaces, [&workspace](const auto& entry) {
        return entry.get() == &workspace;
      });
      if (it == m_unattachedWorkspaces.end()) {
        return reject("workspace is unavailable");
      }
      if (!home->workspaceGroup()->hasCapacity()) {
        return reject("output workspace limit reached");
      }
      auto owned = std::move(*it);
      m_unattachedWorkspaces.erase(it);
      owned->clearDisplacedFrom();
      home->workspaceGroup()->adoptWorkspace(std::move(owned), false);
      return true;
    }
    return workspace.group()->transferTo(workspace, *home->workspaceGroup(), error, true);
  }

  size_t Server::returnAllWorkspacesHome(std::string* error) {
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
          if (Output* home = outputFromName(ws->homeOutput());
              home != nullptr && home->workspaceGroup() != nullptr && home->workspaceGroup() != group) {
            away.push_back(ws->name());
          }
        }
      }
    }
    for (const auto& ws : m_unattachedWorkspaces) {
      if (!ws->homeOutput().empty() && outputFromName(ws->homeOutput()) != nullptr) {
        away.push_back(ws->name());
      }
    }
    size_t moved = 0;
    for (const std::string& name : away) {
      if (Workspace* ws = findWorkspaceByName(name); ws != nullptr && returnWorkspaceHome(*ws, error)) {
        ++moved;
      }
    }
    return moved;
  }

  void Server::recordFocusedWorkspace(Workspace* workspace) {
    if (workspace == nullptr || workspace->scratchpad() || workspace == m_currentFocusedWorkspace) {
      return;
    }
    m_lastFocusedWorkspace = m_currentFocusedWorkspace;
    m_currentFocusedWorkspace = workspace;
  }

  void Server::syncFocusedWorkspace() {
    if (Output* output = outputFromWlr(preferredOutput()); output != nullptr && output->workspaceGroup() != nullptr) {
      recordFocusedWorkspace(output->workspaceGroup()->active());
    }
  }

  void Server::beginWorkspaceBrowse() {
    if (m_workspaceBrowse) {
      return;
    }
    syncFocusedWorkspace();
    m_workspaceBrowse = {.current = m_currentFocusedWorkspace, .last = m_lastFocusedWorkspace};
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->beginBrowse();
      }
    }
  }

  void Server::endWorkspaceBrowse(Workspace* landed) {
    if (!m_workspaceBrowse) {
      return;
    }
    m_currentFocusedWorkspace = m_workspaceBrowse->current;
    m_lastFocusedWorkspace = m_workspaceBrowse->last;
    m_workspaceBrowse.reset();
    recordFocusedWorkspace(landed);
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->endBrowse();
      }
    }
    scheduleIpcWorkspacesEvent();
  }

  void Server::onWorkspaceDestroyed(Workspace* workspace) {
    if (m_lastFocusedWorkspace == workspace) {
      m_lastFocusedWorkspace = nullptr;
    }
    if (m_currentFocusedWorkspace == workspace) {
      m_currentFocusedWorkspace = nullptr;
    }
    if (m_workspaceBrowse) {
      if (m_workspaceBrowse->last == workspace) {
        m_workspaceBrowse->last = nullptr;
      }
      if (m_workspaceBrowse->current == workspace) {
        m_workspaceBrowse->current = nullptr;
      }
    }
  }

  std::expected<Workspace*, std::string> Server::resolveNamedWorkspace(
      std::string_view name, WorkspaceGroup* /*preferred*/, std::string_view /*outputName*/
  ) const {
    if (Workspace* workspace = findWorkspaceByName(name)) {
      return workspace;
    }
    return std::unexpected("unknown workspace: " + std::string(name));
  }

  Output* Server::focusedOutput() const {
    wlr_surface* surface = m_seat->wlr()->keyboard_state.focused_surface;
    if (surface == nullptr) {
      return nullptr;
    }
    if (View* view = View::fromSurface(surface);
        view != nullptr && view->workspace() != nullptr && view->workspace()->group() != nullptr) {
      return view->workspace()->group()->output();
    }
    if (LayerSurface* layer = LayerSurface::fromSurface(surface)) {
      return layer->output();
    }
    return nullptr;
  }

  wlr_box Server::usableAreaAt(double lx, double ly) const {
    wlr_output* output = wlr_output_layout_output_at(m_outputLayout, lx, ly);
    if (output == nullptr) {
      output = preferredOutput();
    }
    if (Output* out = outputFromWlr(output)) {
      wlr_box usable = out->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_outputLayout, output, &fullArea);
    return fullArea;
  }

  void Server::rememberDarkOutput(const Output& output) {
    // Leaving the VT destroys every output too, and those must light up on return.
    if (m_stopping
        || !output.dpmsOff()
        || (m_session != nullptr && !m_session->active)
        || output.wlr()->name == nullptr) {
      return;
    }
#ifndef UMBRIEL_HARNESS
    // A virtual output returns only because someone asked for it. Harness builds use them to stand in for monitors.
    if (wlr_output_is_headless(output.wlr())) {
      return;
    }
#endif
    auto dark = std::make_unique<DarkOutput>();
    dark->server = this;
    dark->connector = output.wlr()->name;
    dark->descriptor = outputDescriptor(output.identity());
    m_darkOutputs.push_back(std::move(dark));
  }

  bool Server::holdDarkOutput(wlr_output* output) {
    if (output->name == nullptr) {
      return false;
    }
    const auto text = [](const char* value) { return value != nullptr ? std::string_view(value) : std::string_view(); };
    const std::string descriptor = outputDescriptor(
        {.connector = output->name,
         .make = text(output->make),
         .model = text(output->model),
         .serial = text(output->serial)}
    );
    const auto it = std::ranges::find_if(m_darkOutputs, [output](const std::unique_ptr<DarkOutput>& dark) {
      return dark->output == nullptr && dark->connector == output->name;
    });
    if (it == m_darkOutputs.end()) {
      return false;
    }
    if ((*it)->descriptor != descriptor) {
      // Another monitor on the same connector was never powered off.
      m_darkOutputs.erase(it);
      return false;
    }
    (*it)->output = output;
    (*it)->destroy.notify = onDarkOutputDestroy;
    wl_signal_add(&output->events.destroy, &(*it)->destroy);
    kLog.info("output '{}': reconnected while powered off, staying off", output->name);
    return true;
  }

  void Server::onDarkOutputDestroy(wl_listener* listener, void* /*data*/) {
    DarkOutput* dark;
    dark = wl_container_of(listener, dark, destroy);
    wl_list_remove(&dark->destroy.link);
    dark->output = nullptr;
    Server* server = dark->server;
    if (server->m_session != nullptr && !server->m_session->active) {
      std::erase_if(server->m_darkOutputs, [dark](const std::unique_ptr<DarkOutput>& entry) {
        return entry.get() == dark;
      });
    }
  }

  bool Server::releaseDarkOutputs(std::string_view requested) {
    std::vector<wlr_output*> returned;
    const size_t erased = std::erase_if(m_darkOutputs, [&](const std::unique_ptr<DarkOutput>& dark) {
      if (!requested.empty()
          && !outputNamesEqual(dark->connector, requested)
          && !outputNamesEqual(dark->descriptor, requested)) {
        return false;
      }
      if (dark->output != nullptr) {
        wl_list_remove(&dark->destroy.link);
        returned.push_back(dark->output);
      }
      return true;
    });
    for (wlr_output* output : returned) {
      addOutput(output);
    }
    return erased > 0;
  }

  void Server::clearDarkOutputs() {
    for (const auto& dark : m_darkOutputs) {
      if (dark->output != nullptr) {
        wl_list_remove(&dark->destroy.link);
      }
    }
    m_darkOutputs.clear();
  }

  void Server::removeOutput(Output* output) {
    rememberDarkOutput(*output);
    m_screenshots.cancelSelection();
    if (m_ipc != nullptr) {
      m_ipc->forgetLiveProducer(*output);
    }
    const bool hadRuntimeEffect = output->screenEffectSlot().runtimeSelector.has_value();
    m_overview->onOutputRemoved(output);
    m_gestures->cancelForOutput(output);
    if (!m_cursor->isPassthrough()) {
      m_cursor->resetMode();
    }
    m_effects.removeOutput(output);
    if (m_insertHint != nullptr && m_insertHint->output() == output) {
      m_insertHint->hideImmediate();
    }
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    {
      wlr_output* dying = output->wlr();
      std::vector<wlr_layer_surface_v1*> toClose;
      for (const auto& ls : m_layerSurfaces) {
        if (ls->layerSurface() != nullptr && ls->layerSurface()->output == dying) {
          toClose.push_back(ls->layerSurface());
        }
      }
      for (wlr_layer_surface_v1* ls : toClose) {
        wlr_layer_surface_v1_destroy(ls);
      }
    }
    // Dropping the snapshot unregisters it and destroys its scene tree.
    std::erase_if(m_closeSnapshots, [this, output](const std::unique_ptr<CloseSnapshot>& snap) {
      if (!snap->animatesOn(output)) {
        return false;
      }
      unregisterAnimatable(snap.get());
      return true;
    });

    Output* fallback = nullptr;
    for (const auto& entry : m_outputs) {
      // Prefer a live monitor: rehoming windows onto a disabled one would
      // strand them off-screen.
      if (entry.get() != output && entry->wlr()->enabled) {
        fallback = entry.get();
        break;
      }
    }

    reassignOutputViews(output, fallback);
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->releaseOutput(output);
    }

    if (m_sessionLock != nullptr) {
      m_sessionLock->forgetOutput(output->wlr());
    }
    std::erase_if(m_outputs, [output](const std::unique_ptr<Output>& entry) { return entry.get() == output; });
    // Undocking must leave a reachable prompt even if the saved layout disabled the lid display.
    if (loginSession() && !m_stopping && !fallback) {
      for (const auto& remaining : m_outputs) {
        if (setOutputEnabled(*remaining, true)) {
          break;
        }
      }
    }
    if (!m_stopping && m_ipc) {
      m_ipc->cancelOutputPreview();
    }
    if (hadRuntimeEffect && !m_stopping) {
      m_effects.prepare(m_renderer);
    }
    markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_sessionLocked) {
      updateLockBlank();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    // Scratchpad and pinned views rehome without going through setWorkspace.
    refreshSurfaceScales();
  }

  void Server::reassignOutputViews(Output* source, Output* destination) {
    if (source == nullptr || source == destination) {
      return;
    }
    WorkspaceGroup* sourceGroup = source->workspaceGroup();
    Workspace* targetWorkspace = destination != nullptr && destination->workspaceGroup() != nullptr
        ? destination->workspaceGroup()->active()
        : nullptr;
    const char* sourceName = source->wlr()->name;
    if (sourceGroup != nullptr
        && sourceGroup->active() != nullptr
        && !sourceGroup->active()->displacedWorkspace()
        && sourceName != nullptr) {
      const auto existing = std::ranges::find_if(m_displacedWorkspaceSelections, [sourceName](const auto& selection) {
        return selection.outputName == sourceName;
      });
      if (existing == m_displacedWorkspaceSelections.end()) {
        m_displacedWorkspaceSelections.push_back({
            .outputName = sourceName,
            .workspaceName = sourceGroup->active()->name(),
            .workspaceIndex = sourceGroup->active()->index(),
            .workspaceNamed = sourceGroup->active()->named(),
        });
      }
    }
    if (sourceGroup != nullptr) {
      sourceGroup->invalidateLaunchReservations();
    }
    const auto rememberWorkspace = [this](Workspace* workspace, Output* output, bool tiledOnly) {
      std::shared_ptr<const DisplacedWorkspace> origin = workspace->displacedWorkspace();
      if (!origin) {
        const OutputIdentity identity = output->identity();
        origin = std::make_shared<const DisplacedWorkspace>(DisplacedWorkspace{
            .outputName = std::string(identity.connector),
            .outputMake = std::string(identity.make),
            .outputModel = std::string(identity.model),
            .outputSerial = std::string(identity.serial),
            .workspaceName = workspace->name(),
            .workspaceIndex = workspace->index(),
            .workspaceNamed = workspace->named(),
            .configGeneration = configStore().generation(),
            .layoutModeOverride = workspace->layoutModeOverride(),
            .transferredLayout =
                workspace->transferred() ? std::make_optional(workspace->layoutConfig()) : std::nullopt,
        });
      }
      const wlr_box outputBox = output->layoutBox();
      const LayoutCapture capture = workspace->scrollingLayout() != nullptr
          ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
          : workspace->layout().captureState();
      for (const auto& view : m_registry.placementRoots()) {
        if (view->workspace() != workspace || view->displacedHome()) {
          continue;
        }
        const auto member = std::ranges::find_if(capture.members, [view = view.get()](const LayoutMember& entry) {
          return entry.view == view;
        });
        if (tiledOnly && member == capture.members.end()) {
          continue;
        }
        if (view->floating()) {
          view->rememberFloatingPosition();
        }
        View::DisplacedHome home{
            .outputName = origin->outputName,
            .workspaceName = origin->workspaceName,
            .workspaceIndex = origin->workspaceIndex,
            .workspaceNamed = origin->workspaceNamed,
            .layoutSnapshot = nullptr,
            .layoutMember = 0,
            .ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent,
            .pendingNamedScrollingColumnExtentPx = std::nullopt,
            .pendingNamedScrollingColumnExtent = std::nullopt,
            .layoutModeOverride = workspace->layoutModeOverride(),
            .floatingOutputPosition = std::nullopt,
            .configGeneration = configStore().generation(),
            .layoutProtectionOnly = tiledOnly,
            .workspaceOrigin = origin,
        };
        if (view->floating() && outputBox.width > 0 && outputBox.height > 0) {
          home.floatingOutputPosition = {{
              static_cast<double>(view->layoutTargetX() - outputBox.x) / outputBox.width,
              static_cast<double>(view->layoutTargetY() - outputBox.y) / outputBox.height,
          }};
        }
        if (member != capture.members.end()) {
          home.layoutSnapshot = capture.snapshot;
          home.layoutMember = member->id;
        }
        view->markDisplaced(std::move(home));
      }
      return origin;
    };

    if (sourceGroup != nullptr) {
      std::vector<View*> leaving;
      for (const auto& view : m_registry.placementRoots()) {
        Workspace* workspace = view->workspace();
        if (workspace == nullptr || workspace->group() != sourceGroup) {
          continue;
        }
        leaving.push_back(view.get());
      }

      struct EvacuatedWorkspace {
        std::shared_ptr<WorkspaceLaunchAnchor> source;
        std::shared_ptr<const DisplacedWorkspace> origin;
        ResolvedLayoutConfig layout;
        std::optional<LayoutMode> layoutOverride;
        LayoutCapture capture;
        std::vector<View*> views;
        View* focused = nullptr;
      };
      std::vector<EvacuatedWorkspace> workspaces;
      // Capture every source before moving a view. Reservation anchors keep
      // dynamic reconciliation from deleting the batches still being moved.
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        Workspace* workspace = sourceGroup->workspaceAt(index);
        if (workspace->named()) {
          continue;
        }
        refreshDisplacedWorkspace(*workspace);
        EvacuatedWorkspace batch{
            .source = workspace->reserveForLaunch(),
            .origin = rememberWorkspace(workspace, source, false),
            .layout = workspace->layoutConfig(),
            .layoutOverride = workspace->layoutModeOverride(),
            .capture = workspace->scrollingLayout() != nullptr
                ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
                : workspace->layout().captureState(),
            .views = {},
            .focused = workspace->focusedView(),
        };
        for (View* view : leaving) {
          if (view->workspace() == workspace) {
            batch.views.push_back(view);
          }
        }
        if (!batch.views.empty()) {
          workspaces.push_back(std::move(batch));
        }
      }

      bool protectedFallback = false;
      for (const EvacuatedWorkspace& batch : workspaces) {
        const bool hasOrdinaryViews =
            std::ranges::any_of(batch.views, [](const View* view) { return !view->pinned(); });
        Workspace* refuge =
            hasOrdinaryViews ? displacedWorkspaceDestination(batch.origin, destination, source) : targetWorkspace;
        const bool separate = refuge != nullptr && refuge->displacedWorkspace() != nullptr;
        const auto hold = refuge != nullptr ? refuge->reserveForLaunch() : nullptr;
        bool capturedLayout = false;
        if (separate) {
          refuge->applyLayoutConfig(batch.layout);
          if (batch.layoutOverride) {
            refuge->overrideLayoutMode(*batch.layoutOverride);
          }
          capturedLayout = batch.capture.snapshot != nullptr
              && refuge->layout().restoreState(*batch.capture.snapshot, batch.capture.members);
        } else if (refuge != nullptr && !protectedFallback) {
          // Only exhausted inventories need to mix with a native workspace.
          // Keep its clean layout available for the existing restore path.
          rememberWorkspace(refuge, refuge->group()->output(), true);
          protectedFallback = true;
        }
        for (View* view : batch.views) {
          if (view->displacedHome() && view->displacedHome()->layoutProtectionOnly) {
            View::DisplacedHome home = *view->displacedHome();
            home.layoutProtectionOnly = false;
            view->markDisplaced(std::move(home));
          }
          const bool floating = view->floating();
          Workspace* target = view->pinned() ? targetWorkspace : refuge;
          view->setWorkspace(target, !capturedLayout || target != refuge);
          if (floating && target != nullptr) {
            view->restoreFloatingPosition(false);
          }
        }
        if (separate) {
          refuge->setFocusedView(batch.focused);
          if (capturedLayout && refuge->scrollingLayout() != nullptr) {
            refuge->scrollingLayout()->restoreSnapshotViewport(
                *batch.capture.snapshot, refuge->scrollViewportExtent(), false
            );
          }
          refuge->markArrange(false);
        }
      }
      // Evacuate named workspaces as whole objects after anonymous indices are captured so their immutable IDs,
      // layouts, tabs, and views survive hotplug without shifting anonymous workspace indices.
      // Names, not pointers: each transfer reconciles the source, which can prune an emptied ephemeral workspace.
      std::vector<std::string> namedWorkspaces;
      for (size_t i = 0; i < sourceGroup->workspaceCount(); ++i) {
        Workspace* ws = sourceGroup->workspaceAt(i);
        if (ws->named()) {
          // Detaching earlier entries renumbers the strip. Preserve the original privacy position before that.
          ws->rememberCaptureContext();
          namedWorkspaces.push_back(ws->name());
        }
      }
      for (const std::string& name : namedWorkspaces) {
        Workspace* ws = findWorkspaceByName(name);
        if (ws == nullptr || ws->group() != sourceGroup) {
          continue;
        }
        if (!ws->persistent() && !ws->hasViews() && !ws->launchReserved()) {
          continue;
        }
        if (!ws->displacedFrom()) {
          ws->setDisplacedFrom(source->identity());
        }
        if (destination != nullptr
            && destination->workspaceGroup() != nullptr
            && destination->workspaceGroup()->hasCapacity()) {
          sourceGroup->transferTo(*ws, *destination->workspaceGroup(), nullptr, false, false);
        } else if (auto detached = sourceGroup->detachWorkspace(*ws)) {
          m_unattachedWorkspaces.push_back(std::move(detached));
        }
      }
    }
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->moveOutput(source, destination);
    }
    if (sourceGroup != nullptr) {
      // A disabled output draws no frame to finish its now-empty layouts.
      sourceGroup->reconcileDynamic();
      sourceGroup->flushArrange();
    }
  }

  void Server::refreshDisplacedWorkspace(Workspace& workspace) {
    const auto& origin = workspace.displacedWorkspace();
    if (!origin) {
      return;
    }
    const auto belongsToOrigin = [&origin](const View::DisplacedHome& home) {
      return home.outputName == origin->outputName
          && home.workspaceName == origin->workspaceName
          && home.workspaceIndex == origin->workspaceIndex
          && home.workspaceNamed == origin->workspaceNamed;
    };
    // An unmapped peer still needs its slot in the original complete snapshot.
    // Otherwise the live temporary layout is authoritative, including edits
    // and new members made while the original output was absent.
    if (std::ranges::any_of(m_registry.all(), [&belongsToOrigin](const auto& view) {
          return !view->mapped()
              && view->displacedHome()
              && view->displacedHome()->layoutSnapshot
              && belongsToOrigin(*view->displacedHome());
        })) {
      return;
    }
    const LayoutCapture capture = workspace.scrollingLayout() != nullptr
        ? workspace.scrollingLayout()->captureStateForViewport(workspace.scrollViewportExtent())
        : workspace.layout().captureState();
    for (const LayoutMember& member : capture.members) {
      View* view = member.view;
      if (view == nullptr || !view->mapped() || !view->displacedHome() || !belongsToOrigin(*view->displacedHome())) {
        continue;
      }
      View::DisplacedHome home = *view->displacedHome();
      home.layoutSnapshot = capture.snapshot;
      home.layoutMember = member.id;
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent;
      view->markDisplaced(std::move(home));
    }
  }

  Workspace* Server::displacedWorkspaceDestination(
      const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded
  ) {
    const auto onOutput = [&](Output* output) -> Workspace* {
      if (output == nullptr
          || output == excluded
          || !output->desktopEnabled()
          || !output->wlr()->enabled
          || output->workspaceGroup() == nullptr) {
        return nullptr;
      }
      return output->workspaceGroup()->displacedDestination(home);
    };
    if (Workspace* workspace = onOutput(preferred)) {
      return workspace;
    }
    for (const auto& output : m_outputs) {
      if (output.get() != preferred) {
        if (Workspace* workspace = onOutput(output.get())) {
          return workspace;
        }
      }
    }
    if (preferred != nullptr
        && preferred != excluded
        && preferred->wlr()->enabled
        && preferred->workspaceGroup() != nullptr) {
      kLog.warn(
          "all enabled outputs reached the workspace limit; merging displaced workspace {} from {}",
          home->workspaceName, home->outputName
      );
      WorkspaceGroup* group = preferred->workspaceGroup();
      if (!group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (!group->workspaceAt(index)->displacedWorkspace()) {
          return group->workspaceAt(index);
        }
      }
    }
    return nullptr;
  }

  // Deferred to idle: outputs come back one at a time, and a returning one has no workspace group until addOutput is
  // done with it.
  void Server::scheduleDisplacedViewRestore() {
    if (m_displacedRestoreIdle != nullptr) {
      return;
    }
    m_displacedRestoreIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onDisplacedRestoreIdle, this);
    if (m_displacedRestoreIdle == nullptr) {
      kLog.error("failed to register displaced window restore idle source");
    }
  }

  void Server::onDisplacedRestoreIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_displacedRestoreIdle = nullptr;
    server->restoreDisplacedViews();
  }

  void Server::restoreDisplacedViews() {
    reconcileDeclaredWorkspaces();
    Output* fallback = outputFromWlr(preferredOutput());
    if (fallback == nullptr) {
      return;
    }
    const auto nativeFallback = [](WorkspaceGroup* group) -> Workspace* {
      if (group->active() != nullptr && !group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (!workspace->displacedWorkspace()) {
          return workspace;
        }
      }
      return nullptr;
    };
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          refreshDisplacedWorkspace(*group->workspaceAt(index));
        }
      }
    }
    std::vector<View*> displaced;
    for (const auto& entry : m_registry.all()) {
      if (entry->displacedHome()) {
        displaced.push_back(entry.get());
      }
    }
    const auto homeIsAvailable = [this](const View* view) {
      const View::DisplacedHome& home = *view->displacedHome();
      Output* output = outputFromName(home.outputName);
      return output != nullptr && output->workspaceGroup() != nullptr;
    };
    // Available homes go first, before refugees can occupy their layouts.
    // Within an output, resolving and populating numbered workspaces in order
    // lets a dynamic group create workspace N+1 before it is requested.
    std::ranges::sort(displaced, [homeIsAvailable](const View* lhs, const View* rhs) {
      const View::DisplacedHome& left = *lhs->displacedHome();
      const View::DisplacedHome& right = *rhs->displacedHome();
      const bool leftAvailable = homeIsAvailable(lhs);
      const bool rightAvailable = homeIsAvailable(rhs);
      if (leftAvailable != rightAvailable) {
        return leftAvailable;
      }
      if (leftAvailable && left.layoutProtectionOnly != right.layoutProtectionOnly) {
        return !left.layoutProtectionOnly;
      }
      if (left.outputName != right.outputName) {
        return left.outputName < right.outputName;
      }
      return left.workspaceIndex != right.workspaceIndex ? left.workspaceIndex < right.workspaceIndex
                                                         : left.workspaceName < right.workspaceName;
    });

    struct RestoredViewport {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      Workspace* workspace = nullptr;
      bool geometryUnchanged = false;
    };
    std::vector<RestoredViewport> restoredViewports;
    size_t restored = 0;

    for (size_t first = 0; first < displaced.size();) {
      const View::DisplacedHome groupHome = *displaced[first]->displacedHome();
      size_t last = first + 1;
      while (last < displaced.size()) {
        const View::DisplacedHome& candidate = *displaced[last]->displacedHome();
        if (candidate.outputName != groupHome.outputName
            || candidate.workspaceName != groupHome.workspaceName
            || candidate.workspaceIndex != groupHome.workspaceIndex
            || candidate.workspaceNamed != groupHome.workspaceNamed
            || candidate.layoutProtectionOnly != groupHome.layoutProtectionOnly) {
          break;
        }
        ++last;
      }

      Output* target = outputFromName(groupHome.outputName);
      WorkspaceGroup* targetGroup = target != nullptr ? target->workspaceGroup() : nullptr;
      const bool homeAvailable = targetGroup != nullptr;
      Workspace* workspace = nullptr;
      std::shared_ptr<WorkspaceLaunchAnchor> refugeHold;
      if (!homeAvailable) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          if (view->pinned() && view->workspace() == nullptr) {
            view->setWorkspace(fallback->workspaceGroup()->active());
            view->restoreFloatingPosition(false);
            ++restored;
          }
        }
        const bool needsRefuge = std::ranges::any_of(
            displaced.begin() + static_cast<std::ptrdiff_t>(first),
            displaced.begin() + static_cast<std::ptrdiff_t>(last),
            [](const View* view) { return !view->pinned() && view->workspace() == nullptr; }
        );
        if (!needsRefuge) {
          first = last;
          continue;
        }
        workspace = groupHome.workspaceOrigin ? displacedWorkspaceDestination(groupHome.workspaceOrigin, fallback)
                                              : fallback->workspaceGroup()->active();
        if (workspace == nullptr || !workspace->displacedWorkspace()) {
          if (workspace != nullptr) {
            for (size_t index = first; index < last; ++index) {
              View* view = displaced[index];
              if (view->workspace() == nullptr) {
                const bool floating = view->floating();
                view->setWorkspace(workspace);
                if (floating) {
                  view->restoreFloatingPosition(false);
                }
                ++restored;
              }
            }
          }
          first = last;
          continue;
        }
        refugeHold = workspace->reserveForLaunch();
        targetGroup = workspace->group();
        target = targetGroup->output();
      } else if (groupHome.workspaceOrigin && groupHome.workspaceOrigin->transferredLayout) {
        workspace = targetGroup->restoreTransferredWorkspace(*groupHome.workspaceOrigin);
      } else if (groupHome.workspaceNamed) {
        workspace = targetGroup->workspaceNamed(groupHome.workspaceName);
      } else {
        if (targetGroup->dynamic()) {
          // A recreated dynamic group starts with its configured names and
          // sentinel. Materialize the saved anonymous position before
          // restoring its surviving windows.
          while (targetGroup->workspaceCount() <= groupHome.workspaceIndex) {
            if (targetGroup->insertDynamicWorkspace(targetGroup->workspaceCount()) == nullptr) {
              break;
            }
          }
        }
        workspace = targetGroup->workspaceAt(groupHome.workspaceIndex);
        if (targetGroup->dynamic() && workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          workspace = targetGroup->insertDynamicWorkspace(groupHome.workspaceIndex);
        }
      }
      if (workspace != nullptr && workspace->displacedWorkspace() && homeAvailable) {
        workspace = nullptr;
      }
      const bool selectorMatched = workspace != nullptr;
      if (workspace == nullptr) {
        workspace = nativeFallback(targetGroup);
      }
      if (workspace == nullptr) {
        first = last;
        continue;
      }
      // Restoring a view reconciles the group it leaves, which could prune this destination while it is still empty.
      const std::shared_ptr<WorkspaceLaunchAnchor> destinationHold = workspace->reserveForLaunch();
      const auto applyPendingNamedScrollingColumnExtent = [workspace](View* view, const View::DisplacedHome& home) {
        if ((!home.pendingNamedScrollingColumnExtentPx && !home.pendingNamedScrollingColumnExtent)
            || !view->namedScrollingColumnName()) {
          return;
        }
        ScrollingLayout* scrolling = workspace->scrollingLayout();
        const int column = scrolling != nullptr ? scrolling->columnOf(view) : -1;
        if (column >= 0) {
          if (home.pendingNamedScrollingColumnExtentPx) {
            scrolling->setWidthFromPixels(
                column, workspace->scrollViewportExtent(), *home.pendingNamedScrollingColumnExtentPx
            );
          } else if (home.pendingNamedScrollingColumnExtent) {
            scrolling->setWidthFraction(column, *home.pendingNamedScrollingColumnExtent);
          }
          workspace->markArrange(false);
        }
      };

      struct SnapshotCandidate {
        std::shared_ptr<const LayoutSnapshot> snapshot;
        std::vector<View*> views;
        View::DisplacedHome representative;
      };
      std::vector<SnapshotCandidate> candidates;
      if (selectorMatched) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          const View::DisplacedHome& home = *view->displacedHome();
          if (!view->tiled() || home.layoutSnapshot == nullptr) {
            continue;
          }
          auto candidate = std::ranges::find_if(candidates, [&home](const SnapshotCandidate& entry) {
            return entry.snapshot.get() == home.layoutSnapshot.get();
          });
          if (candidate == candidates.end()) {
            candidates.push_back({
                .snapshot = home.layoutSnapshot,
                .views = {},
                .representative = home,
            });
            candidate = std::prev(candidates.end());
          }
          candidate->views.push_back(view);
        }
      }

      SnapshotCandidate* exact = nullptr;
      for (SnapshotCandidate& candidate : candidates) {
        if (exact == nullptr
            || candidate.views.size() > exact->views.size()
            || (candidate.views.size() == exact->views.size()
                && candidate.snapshot->memberCount() > exact->snapshot->memberCount())) {
          exact = &candidate;
        }
      }
      if (exact != nullptr
          && workspace->layoutMode() != exact->snapshot->mode()
          && exact->representative.layoutModeOverride.has_value()
          && *exact->representative.layoutModeOverride == exact->snapshot->mode()
          && exact->representative.configGeneration == configStore().generation()) {
        workspace->overrideLayoutMode(*exact->representative.layoutModeOverride);
      }
      if (exact != nullptr && workspace->layoutMode() != exact->snapshot->mode()) {
        exact = nullptr;
      }
      const bool snapshotMemberIsUnmapped = exact != nullptr
          && std::ranges::any_of(displaced.begin() + static_cast<std::ptrdiff_t>(first),
                                 displaced.begin() + static_cast<std::ptrdiff_t>(last), [exact](const View* view) {
                                   const auto& home = view->displacedHome();
                                   return !view->mapped()
                                       && home.has_value()
                                       && home->layoutSnapshot.get() == exact->snapshot.get();
                                 });

      std::vector<View*> exactViews;
      if (exact != nullptr) {
        for (View* view : exact->views) {
          const bool ownsNamedScrollingColumnExtent = view->displacedHome()->ownsNamedScrollingColumnExtent;
          view->setWorkspace(workspace, false);
          view->m_ownsNamedScrollingColumnExtent = ownsNamedScrollingColumnExtent;
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            exactViews.push_back(view);
          }
        }
      }

      if (exact != nullptr && !exactViews.empty()) {
        std::vector<View*> previousOrder;
        for (const Column& column : workspace->layout().columns()) {
          for (View* view : column.views) {
            if (view != nullptr && std::ranges::find(previousOrder, view) == previousOrder.end()) {
              previousOrder.push_back(view);
            }
          }
        }
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && workspace->layout().columnOf(view) >= 0) {
            workspace->layoutDetach(view, false);
          }
        }

        std::vector<LayoutMember> members;
        members.reserve(exactViews.size());
        for (View* view : exactViews) {
          const View::DisplacedHome& home = *view->displacedHome();
          members.push_back({.id = home.layoutMember, .view = view});
        }
        const bool restoredState = workspace->layout().restoreState(*exact->snapshot, members);
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            workspace->layoutAttach(view);
          }
        }
        if (!restoredState) {
          for (View* view : exactViews) {
            if (view->workspace() == workspace && view->mapped() && view->tiled()) {
              workspace->layoutAttach(view);
            }
          }
        } else {
          if (workspace->scrollingLayout() != nullptr) {
            restoredViewports.push_back({
                .snapshot = exact->snapshot,
                .workspace = workspace,
                .geometryUnchanged = exact->representative.configGeneration == configStore().generation(),
            });
          }
          workspace->markArrange(false);
        }
        for (View* view : exactViews) {
          applyPendingNamedScrollingColumnExtent(view, *view->displacedHome());
        }
        restored += exactViews.size();
      }

      const bool foreignRefugeesRemain =
          std::ranges::any_of(m_registry.all(), [&groupHome, workspace](const auto& entry) {
            const auto& home = entry->displacedHome();
            return entry->workspace() == workspace && home.has_value() && home->outputName != groupHome.outputName;
          });
      const bool retainLayoutProtection =
          exact != nullptr && exact->representative.layoutProtectionOnly && foreignRefugeesRemain;
      const auto retainHome = [exact, retainLayoutProtection, snapshotMemberIsUnmapped, selectorMatched, workspace,
                               homeAvailable](const View* view) {
        const auto& home = view->displacedHome();
        if (!home) {
          return false;
        }
        return !homeAvailable
            || (retainLayoutProtection && home->layoutProtectionOnly)
            || (snapshotMemberIsUnmapped && home->layoutSnapshot.get() == exact->snapshot.get())
            || (!view->mapped()
                && selectorMatched
                && home->layoutSnapshot != nullptr
                && workspace->layoutMode() == home->layoutSnapshot->mode());
      };

      for (size_t index = first; index < last; ++index) {
        View* view = displaced[index];
        if (!homeAvailable && view->pinned()) {
          continue;
        }
        if (std::ranges::find(exactViews, view) != exactViews.end()) {
          if (!retainHome(view)) {
            view->clearDisplaced();
          }
          continue;
        }
        const View::DisplacedHome home = *view->displacedHome();
        const bool floating = view->floating();
        if (!retainHome(view)) {
          view->clearDisplaced();
        }
        const bool moved = view->workspace() != workspace;
        if (moved) {
          view->setWorkspace(workspace);
        }
        applyPendingNamedScrollingColumnExtent(view, home);
        if (floating && home.floatingOutputPosition && target != nullptr) {
          const wlr_box outputBox = target->layoutBox();
          if (outputBox.width > 0 && outputBox.height > 0) {
            view->cancelPositionAnimation();
            // The fractions are proportional to the output box; on a smaller output the result can resolve outside
            // the grabbable margin, so the placement is clamped like any other restore.
            const FloatingPoint restored{
                .x = outputBox.x + static_cast<int>(std::lround((*home.floatingOutputPosition)[0] * outputBox.width)),
                .y = outputBox.y + static_cast<int>(std::lround((*home.floatingOutputPosition)[1] * outputBox.height)),
            };
            const FloatingPoint origin = view->grabbableOrigin(restored, view->floatingUsableArea());
            view->setPosition(origin.x, origin.y);
          }
        } else if (floating && moved) {
          view->restoreFloatingPosition(true);
        }
        restored += moved ? 1 : 0;
      }

      first = last;
    }

    if (m_scratchpadManager != nullptr) {
      restored += m_scratchpadManager->restoreDisplaced(fallback);
    }

    // A fixed-size client can finish mapping while every output is absent. It never had a workspace, so it has no
    // displaced home for the restore pass above to find. Scratchpad entries are intentionally workspace-less; attach
    // every other mapped orphan once an output can own it.
    WorkspaceGroup* fallbackGroup = fallback->workspaceGroup();
    Workspace* refuge = fallbackGroup != nullptr ? fallbackGroup->active() : nullptr;
    if (refuge != nullptr) {
      for (const auto& entry : m_registry.placementRoots()) {
        View* view = entry.get();
        if (!view->mapped()
            || view->workspace() != nullptr
            || (m_scratchpadManager != nullptr && m_scratchpadManager->contains(view))) {
          continue;
        }
        const bool floating = view->floating();
        const bool positioned = view->m_positioned;
        const ResolvedWindowRule rule = view->resolvedRules();
        if (!view->attachToAvailableWorkspace(rule, LayoutAttachOrigin::ExistingView)) {
          continue;
        }
        if (floating) {
          if (positioned) {
            view->restoreFloatingPosition(false);
          } else {
            view->placeInUsableArea(rule.defaultPosition);
          }
          if (Workspace* workspace = view->workspace()) {
            workspace->syncViewPresentation(view);
          }
        }
        ++restored;
      }
    }

    bool workspaceSelectionRestored = false;
    for (auto selection = m_displacedWorkspaceSelections.begin(); selection != m_displacedWorkspaceSelections.end();) {
      Output* output = outputFromName(selection->outputName);
      WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
      if (group == nullptr) {
        ++selection;
        continue;
      }

      Workspace* workspace = selection->workspaceNamed ? group->workspaceNamed(selection->workspaceName) : nullptr;
      if (!selection->workspaceNamed && group->dynamic()) {
        while (group->workspaceCount() <= selection->workspaceIndex) {
          if (group->insertDynamicWorkspace(group->workspaceCount()) == nullptr) {
            break;
          }
        }
        workspace = group->workspaceAt(selection->workspaceIndex);
        if (workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          Workspace* inserted = group->insertDynamicWorkspace(selection->workspaceIndex);
          workspace = inserted != nullptr ? inserted : group->active();
        }
      }
      if (workspace == nullptr && group->workspaceCount() > 0) {
        workspace = group->workspaceAt(std::min(selection->workspaceIndex, group->workspaceCount() - 1));
      }
      if (workspace != nullptr && workspace->displacedWorkspace()) {
        workspace = nativeFallback(group);
      }
      if (workspace == nullptr) {
        ++selection;
        continue;
      }
      group->activate(workspace, false);
      selection = m_displacedWorkspaceSelections.erase(selection);
      workspaceSelectionRestored = true;
    }

    if (restored > 0) {
      kLog.info("restored {} displaced windows", restored);
      refreshSurfaceScales();
    }
    if (restored > 0 || workspaceSelectionRestored) {
      m_focus.refocus();
    }

    // Refocus can reveal another scrolling lane. Reapply the snapshot anchor
    // synchronously while both the snapshot and its surviving views are alive.
    for (const RestoredViewport& restoredViewport : restoredViewports) {
      Workspace* workspace = restoredViewport.workspace;
      if (workspace == nullptr || workspace->layoutMode() != restoredViewport.snapshot->mode()) {
        continue;
      }
      if (ScrollingLayout* scrolling = workspace->scrollingLayout(); scrolling != nullptr) {
        scrolling->restoreSnapshotViewport(
            *restoredViewport.snapshot, workspace->scrollViewportExtent(), restoredViewport.geometryUnchanged
        );
      }
      workspace->markArrange(false);
    }
    if (restored > 0 || workspaceSelectionRestored) {
      scheduleIpcWindowsEvent();
    }
  }

  void Server::onOutputManagerApply(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerApply);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void Server::onOutputManagerTest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerTest);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void Server::onOutputLayoutChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_outputLayoutChange);
    self->m_screenshots.cancelSelection();
    self->markDirty(Dirty::Backdrop);
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (!self->m_deferOutputManagerConfig) {
      self->updateOutputManagerConfig();
    }
    self->m_cursor->handleOutputLayoutChange();
    if (self->m_xwayland != nullptr) {
      self->m_xwayland->handleOutputLayoutChange();
    }
    if (self->m_eisInput != nullptr) {
      self->m_eisInput->updateOutputs();
    }
    if (self->m_inputCapture != nullptr) {
      self->m_inputCapture->updateOutputs();
    }
  }

  void Server::updateOutputManagerConfig() {
    // Every output state change that output management publishes also changes the IPC output listing.
    scheduleIpcOutputsEvent();
    if (m_inputCapture != nullptr && !m_deferOutputManagerConfig) {
      m_inputCapture->updateOutputs();
    }
    if (m_outputManager == nullptr || m_deferOutputManagerConfig) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled();
      if (wlr_output_layout_output* lo = wlr_output_layout_get(m_outputLayout, output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_outputManager, cfg);
  }

  void Server::finishGreeterLayout() {
    const bool applied = applyGreeterLayout(*m_greeterLayout);
    // A partial reconnect can still be followed by the remaining outputs.
    if (!applied && !m_greeter.login()) {
      m_greeterLayout.reset();
    }
    for (const auto& output : m_outputs) {
      output->finishGreeterLayout(applied);
    }
  }

  bool Server::applyGreeterLayout(const GreeterLayout& layout) {
    if (layout.size() != m_outputs.size()) {
      return false;
    }
    std::unique_ptr<wlr_output_configuration_v1, decltype(&wlr_output_configuration_v1_destroy)> request(
        wlr_output_configuration_v1_create(), wlr_output_configuration_v1_destroy
    );
    if (!request) {
      return false;
    }
    bool changed = false;
    for (const auto& output : m_outputs) {
      auto* device = output->wlr();
      const auto match = matchGreeterHead(layout, output->identity(), device);
      if (!match) {
        return false;
      }
      auto* head = wlr_output_configuration_head_v1_create(request.get(), device);
      if (!head) {
        return false;
      }
      const auto& saved = match->display;
      changed |= saved.enabled != output->desktopEnabled();
      head->state.enabled = saved.enabled;
      if (!saved.enabled) {
        continue;
      }
      auto& state = head->state;
      state.mode = match->mode;
      state.x = saved.x;
      state.y = saved.y;
      state.scale = static_cast<float>(saved.scale);
      state.transform = static_cast<wl_output_transform>(saved.transform);
      const auto box = output->layoutBox();
      changed |= !match->matchesGeometry(*device, {box.x, box.y});
    }
    if (!changed) {
      return true;
    }
    if (!applyOutputManagerConfig(request.release(), false)) {
      kLog.warn("could not apply login display layout");
      return false;
    }
    return true;
  }

  bool Server::initialOutputEnabled(const Output& output) {
    if (const std::optional<bool> override = m_outputEnableOverrides.resolve(output.identity())) {
      return *override;
    }
    return output.configuredEnabled();
  }

  void Server::rememberOutputEnableOverride(const Output& output, bool enabled) {
    m_outputEnableOverrides.remember(output.identity(), enabled);
  }

  bool Server::commitOutputEnabled(Output& target, bool enabled) {
    wlr_output_configuration_v1* config = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(config, output->wlr());
      head->state.enabled = output.get() == &target ? enabled : output->desktopEnabled();
      const wlr_box box = output->layoutBox();
      head->state.x = box.x;
      head->state.y = box.y;
      if (output.get() == &target && enabled) {
        target.stageConfiguredHead(head->state);
      }
    }
    return applyOutputManagerConfig(config, false);
  }

  bool Server::setOutputEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || commitOutputEnabled(output, enabled);
  }

  bool Server::applyOutputManagerConfig(wlr_output_configuration_v1* config, bool testOnly) {
    if (m_stopping || (!testOnly && m_ipc && m_ipc->outputPreviewActive())) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }
    size_t statesLen = 0;
    wlr_backend_output_state* states = wlr_output_configuration_v1_build_state(config, &statesLen);
    if (states == nullptr) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }

    if (loginSession()) {
      // Keep every head for logical placement, but don't modeset a live display when only its neighbour changed.
      const auto unchanged = std::ranges::partition(std::span(states, statesLen), [](const auto& state) {
        return state.base.enabled != state.output->enabled
            || (state.base.enabled && !outputStateMatchesCurrentBackend(state.base, *state.output));
      });
      for (auto& state : unchanged) {
        wlr_output_state_finish(&state.base);
      }
      statesLen -= unchanged.size();
    }

    struct RequestedHead {
      wlr_output_configuration_head_v1* head = nullptr;
      Output* output = nullptr;
      bool wasDesktopEnabled = false;
    };
    std::vector<RequestedHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = outputFromWlr(head->state.output)) {
        requested.push_back({.head = head, .output = output, .wasDesktopEnabled = output->desktopEnabled()});
      }
    }

    // Output management describes logical desktop membership, while DPMS is
    // physical power. Keep an already sleeping logical output asleep. Its
    // advertised backend properties remain available for complete client
    // transactions, but reject changes that cannot be applied while asleep.
    bool sleepingStateValid = true;
    for (size_t i = 0; i < statesLen; ++i) {
      Output* output = outputFromWlr(states[i].output);
      if (output == nullptr || !output->desktopEnabled() || !output->dpmsOff() || !states[i].base.enabled) {
        continue;
      }
      if (!outputStateMatchesCurrentBackend(states[i].base, *states[i].output)) {
        kLog.warn("rejecting output-management property changes for DPMS-off output '{}'", states[i].output->name);
        sleepingStateValid = false;
        continue;
      }
      wlr_output_state_finish(&states[i].base);
      wlr_output_state_init(&states[i].base);
      wlr_output_state_set_enabled(&states[i].base, false);
    }

    std::vector<Output::FrameMask> configuredFrameMasks;
    const auto buildSceneStates = [this, &configuredFrameMasks](
                                      wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending,
                                      size_t pendingLen
                                  ) {
      configuredFrameMasks.clear();
      for (size_t i = 0; i < pendingLen; ++i) {
        Output* output = outputFromWlr(pending[i].output);
        if (output == nullptr) {
          return false;
        }
        const bool enabled = (pending[i].base.committed & WLR_OUTPUT_STATE_ENABLED) != 0 ? pending[i].base.enabled
                                                                                         : pending[i].output->enabled;
        const bool unbound = wlr_output_layout_get(m_outputLayout, pending[i].output) == nullptr;
        if (enabled && (m_sessionLocked || unbound)) {
          configuredFrameMasks.push_back(output->createConfiguredFrameMask(pending[i].base));
          if (!configuredFrameMasks.back()) {
            return false;
          }
        } else if (enabled && loginSession()) {
          // The first frame at the new scale is rendered before the layout changes.
          output->placeStartupFrame(&pending[i].base);
        }
        // This frame is built without the reveal pair, so resume native slide first.
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->abandonReveal();
        }
        // The pending mode, scale or transform may resize the optimized blur cache.
        output->markBlurBackgroundDirty();
        wlr_scene_output_state_options options{};
        options.defer_scratch_retirement = output->shouldDeferScratchRetirement();
        options.swapchain = wlr_output_swapchain_manager_get_swapchain(&manager, pending[i].output);
        // Test frames must carry the same supplied transform as regular frames
        // or the built state silently drops SDR gamut mapping.
        options.color_transform = output->stagedSdrGamutTransform();
        if (!wlr_scene_output_build_state(output->sceneOutput(), &pending[i].base, &options)) {
          kLog.error("failed to build output-management scene state for '{}'", pending[i].output->name);
          return false;
        }
      }
      return true;
    };

    const auto commitSceneStates = [this](wlr_backend_output_state* pending, size_t pendingLen) {
      std::vector<std::unique_ptr<Output::SceneCommit>> observations;
      observations.reserve(pendingLen);
      for (size_t i = 0; i < pendingLen; ++i) {
        if (Output* output = outputFromWlr(pending[i].output)) {
          observations.push_back(std::make_unique<Output::SceneCommit>(*output, pending[i].base));
        }
      }
      // Each output's successful commit event is authoritative even if a later child backend fails the group.
      return wlr_backend_commit(m_backend, pending, pendingLen);
    };

    struct BackendSnapshot {
      wlr_output* output = nullptr;
      bool enabled = false;
      wlr_output_mode* mode = nullptr;
      int width = 0;
      int height = 0;
      int refresh = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      bool adaptiveSyncSupported = false;
      bool adaptiveSyncEnabled = false;
    };
    const auto stageSnapshot = [](wlr_output_state& state, const BackendSnapshot& snapshot, bool enabled) {
      wlr_output_state_set_enabled(&state, enabled);
      if (!enabled) {
        return;
      }
      if (snapshot.mode != nullptr) {
        wlr_output_state_set_mode(&state, snapshot.mode);
      } else {
        wlr_output_state_set_custom_mode(&state, snapshot.width, snapshot.height, snapshot.refresh);
      }
      wlr_output_state_set_scale(&state, snapshot.scale);
      wlr_output_state_set_transform(&state, snapshot.transform);
      if (snapshot.adaptiveSyncSupported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, snapshot.adaptiveSyncEnabled);
      }
    };

    wlr_output_swapchain_manager swapchainManager{};
    wlr_output_swapchain_manager_init(&swapchainManager, m_backend);
    bool swapchainManagerFinished = false;
    bool ok = sleepingStateValid
        && (statesLen == 0 || wlr_output_swapchain_manager_prepare(&swapchainManager, states, statesLen));
    bool commitAttempted = false;
    std::vector<BackendSnapshot> snapshots;
    std::vector<wlr_backend_output_state> rollbackStates;
    if (ok && !testOnly) {
      snapshots.resize(statesLen);
      rollbackStates.resize(statesLen);
      for (size_t i = 0; i < statesLen; ++i) {
        wlr_output* output = states[i].output;
        BackendSnapshot& snapshot = snapshots[i];
        snapshot = {
            .output = output,
            .enabled = output->enabled,
            .mode = output->current_mode,
            .width = output->width,
            .height = output->height,
            .refresh = output->refresh,
            .scale = output->scale,
            .transform = output->transform,
            .adaptiveSyncSupported = output->adaptive_sync_supported,
            .adaptiveSyncEnabled = output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED,
        };
        wlr_backend_output_state& rollback = rollbackStates[i];
        rollback.output = output;
        wlr_output_state_init(&rollback.base);
        stageSnapshot(rollback.base, snapshot, snapshot.enabled);
      }

      ok = buildSceneStates(swapchainManager, states, statesLen);
      if (ok) {
        // Commits can synchronously emit layout changes for mode, scale, and
        // transform updates. Suppress those partial configurations until the
        // logical layout transaction is complete.
        m_deferOutputManagerConfig = true;
        commitAttempted = true;
        ok = statesLen == 0 || commitSceneStates(states, statesLen);
        if (ok) {
          wlr_output_swapchain_manager_apply(&swapchainManager);
        }
      }

      if (!ok && commitAttempted) {
        wlr_output_swapchain_manager_finish(&swapchainManager);
        swapchainManagerFinished = true;
        for (size_t i = 0; i < statesLen; ++i) {
          wlr_output_state_finish(&states[i].base);
          wlr_output_state_init(&states[i].base);
        }

        wlr_output_swapchain_manager rollbackManager{};
        wlr_output_swapchain_manager_init(&rollbackManager, m_backend);
        bool restoredAsGroup =
            wlr_output_swapchain_manager_prepare(&rollbackManager, rollbackStates.data(), rollbackStates.size());
        if (restoredAsGroup) {
          restoredAsGroup = buildSceneStates(rollbackManager, rollbackStates.data(), rollbackStates.size())
              && commitSceneStates(rollbackStates.data(), rollbackStates.size());
        }
        if (restoredAsGroup) {
          wlr_output_swapchain_manager_apply(&rollbackManager);
        }
        wlr_output_swapchain_manager_finish(&rollbackManager);

        // Release any buffers built from the grouped rollback swapchains
        // before trying a one-output recovery path.
        for (wlr_backend_output_state& rollback : rollbackStates) {
          wlr_output_state_finish(&rollback.base);
        }
        rollbackStates.clear();

        const auto restoreEnabled = [this, &buildSceneStates, &commitSceneStates,
                                     &stageSnapshot](const BackendSnapshot& snapshot) {
          wlr_backend_output_state restore{};
          restore.output = snapshot.output;
          wlr_output_state_init(&restore.base);
          stageSnapshot(restore.base, snapshot, true);

          wlr_output_swapchain_manager manager{};
          wlr_output_swapchain_manager_init(&manager, m_backend);
          bool restored = wlr_output_swapchain_manager_prepare(&manager, &restore, 1);
          if (restored) {
            restored = buildSceneStates(manager, &restore, 1) && commitSceneStates(&restore, 1);
          }
          if (restored) {
            wlr_output_swapchain_manager_apply(&manager);
          }
          wlr_output_swapchain_manager_finish(&manager);
          wlr_output_state_finish(&restore.base);
          return restored;
        };

        // A successful child-backend commit can change the remembered mode of
        // an output which was disabled before the transaction. Restore each
        // such head alone and disable it immediately, avoiding resource
        // pressure from temporarily enabling several dormant heads at once.
        const auto restoreDormant = [&restoreEnabled, &stageSnapshot](const BackendSnapshot& snapshot) {
          wlr_output_state expected{};
          wlr_output_state_init(&expected);
          stageSnapshot(expected, snapshot, true);
          bool restored = (snapshot.mode == nullptr && (snapshot.width <= 0 || snapshot.height <= 0))
              || outputStateMatchesCurrentBackend(expected, *snapshot.output)
              || restoreEnabled(snapshot);
          wlr_output_state_finish(&expected);

          if (snapshot.output->enabled) {
            wlr_output_state disabled{};
            wlr_output_state_init(&disabled);
            wlr_output_state_set_enabled(&disabled, false);
            restored = wlr_output_commit_state(snapshot.output, &disabled) && restored;
            wlr_output_state_finish(&disabled);
          }
          return restored;
        };

        bool restoredIndividually = restoredAsGroup;
        if (restoredAsGroup) {
          for (const BackendSnapshot& snapshot : snapshots) {
            if (!snapshot.enabled && !restoreDormant(snapshot)) {
              restoredIndividually = false;
            }
          }
        } else {
          restoredIndividually = true;
          for (const BackendSnapshot& snapshot : snapshots) {
            if (!snapshot.enabled && !restoreDormant(snapshot)) {
              restoredIndividually = false;
            }
          }
          for (const BackendSnapshot& snapshot : snapshots) {
            if (snapshot.enabled && !restoreEnabled(snapshot)) {
              restoredIndividually = false;
            }
          }
        }

        if (restoredIndividually) {
          if (!restoredAsGroup) {
            kLog.warn("restored a partial output-management commit one output at a time");
          }
        } else {
          kLog.error("failed to restore all outputs after a partial output-management commit");
        }
      }
    }

    if (ok && !testOnly) {
      // Make logical enablement authoritative before any callback can refresh
      // configured output policy and accidentally revive a disabled head.
      for (const RequestedHead& entry : requested) {
        if (!loginSession()) {
          rememberOutputEnableOverride(*entry.output, entry.head->state.enabled);
        }
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }

      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      m_overview->forceClose();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }

      // Layout mutations emit synchronously. Add every destination before
      // removing sources, then publish only the finished transaction.
      for (const RequestedHead& entry : requested) {
        if (entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }
      for (const RequestedHead& entry : requested) {
        if (!entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }

      for (const RequestedHead& entry : requested) {
        if (!entry.wasDesktopEnabled || entry.head->state.enabled) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != entry.output && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(entry.output, fallback);
      }
      scheduleDisplacedViewRestore();
      markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
      if (m_sessionLocked) {
        updateLockBlank();
      }
      updateIdleInhibit();
      updateColorPreferences();
      m_focus.refocus();
      refreshSurfaceScales();
    }
    if (commitAttempted) {
      m_deferOutputManagerConfig = false;
    }

    if (!swapchainManagerFinished) {
      wlr_output_swapchain_manager_finish(&swapchainManager);
    }
    for (size_t i = 0; i < statesLen; ++i) {
      wlr_output_state_finish(&states[i].base);
    }
    for (wlr_backend_output_state& rollback : rollbackStates) {
      wlr_output_state_finish(&rollback.base);
    }
    free(states);
    if (ok) {
      wlr_output_configuration_v1_send_succeeded(config);
    } else {
      wlr_output_configuration_v1_send_failed(config);
    }
    wlr_output_configuration_v1_destroy(config);

    if (commitAttempted) {
      updateOutputManagerConfig();
    }
    return ok;
  }

} // namespace umbriel
