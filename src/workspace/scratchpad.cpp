#include "workspace/scratchpad.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "config/store.h"
#include "config/workspaces.h"
#include "core/animation_clock.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "layer/layer_surfaces.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad_geometry.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <ranges>
#include <set>
#include <utility>

namespace umbriel {

  namespace {
    constexpr std::chrono::seconds kSpawnTimeout{10};

    bool keepsProportions(std::string_view name) {
      const ScratchpadConfig* definition = scratchpadDefinition(name);
      return definition != nullptr && definition->proportionalSize;
    }

    std::set<std::string, std::less<>> configuredPads() {
      std::set<std::string, std::less<>> names;
      for (const ScratchpadConfig& scratchpad : config().scratchpads) {
        names.emplace(scratchpad.name);
      }
      if (names.empty()) {
        names.emplace(kImplicitScratchpad);
      }
      return names;
    }

    wlr_box usableAreaOf(const DesktopOutputs& outputs, const DesktopOutput* output) {
      if (output == nullptr) {
        return {};
      }
      wlr_box area = output->usableArea();
      if (area.width <= 0 || area.height <= 0) {
        wlr_output_layout_get_box(outputs.layout(), output->wlr(), &area);
      }
      return area;
    }

    bool sameBox(const wlr_box& first, const wlr_box& second) {
      return first.x == second.x && first.y == second.y && first.width == second.width && first.height == second.height;
    }
  } // namespace

  ScratchpadManager::ScratchpadManager(WorkspaceContext context, WorkspaceDisplacement& displacement, Hooks hooks)
      : m_context(std::move(context)), m_displacement(displacement), m_hooks(std::move(hooks)),
        m_pads(m_context.scene, m_roster),
        m_returns(m_context.scene.outputs, m_context.desktop.workspaces, displacement) {
    m_context.scene.clock.add(this);
    m_pads.add(configuredPads());
  }

  ScratchpadManager::~ScratchpadManager() { m_context.scene.clock.remove(this); }

  bool ScratchpadManager::tickAnimations(double nowMsec) {
    const bool moved = m_pads.tick(nowMsec);
    return m_fades.settle() || moved;
  }

  bool ScratchpadManager::hasActiveAnimations() const { return !m_fades.hiding().empty() || m_pads.animating(); }

  bool ScratchpadManager::animatesOn(const DesktopOutput* output) const {
    return m_pads.animatingOn(output) || windowsFadeOn(output);
  }

  bool ScratchpadManager::windowsFadeOn(const DesktopOutput* output) const {
    return std::ranges::any_of(m_fades.hiding(), [this, output](const View* view) {
      return outputFor(view) == output;
    });
  }

  const Scratchpad* ScratchpadManager::padFor(const View* view) const { return m_pads.find(m_roster.padHolding(view)); }

  bool ScratchpadManager::contains(const View* view) const { return !m_roster.padHolding(view).empty(); }

  DesktopOutput* ScratchpadManager::outputFor(const View* view) const {
    const Scratchpad* pad = padFor(view);
    return pad != nullptr ? pad->output : nullptr;
  }

  Workspace* ScratchpadManager::workspaceFor(const View* view) const {
    const Scratchpad* pad = padFor(view);
    return pad != nullptr ? pad->workspace.get() : nullptr;
  }

  std::string_view ScratchpadManager::nameFor(const View* view) const { return m_roster.padHolding(view); }

  void ScratchpadManager::syncWorkspace(Scratchpad& pad) {
    WorkspaceGroup* group = m_context.desktop.workspaces.groupOn(pad.output);
    if (group != nullptr && pad.workspace == nullptr) {
      pad.workspace =
          std::make_unique<Workspace>(m_context, *group, pad.name, resolveScratchpadLayout(config(), pad.name));
      for (View* view : m_roster.windows(pad.name)) {
        if (view->mapped()) {
          view->moveToWorkspace(pad.workspace.get());
        }
      }
    } else if (group != nullptr && pad.workspace->group() != group) {
      pad.workspace->transferTo(*group, pad.workspace->index());
    } else if (group == nullptr && pad.workspace != nullptr) {
      // shortcut: parking drops a tiled pad's arrangement; members rejoin in entry order. Upgrade with
      // Layout::captureState if users lose layouts on monitor loss.
      for (View* view : m_roster.windows(pad.name)) {
        view->setWorkspace(nullptr, false);
        view->stacking().setParent(m_context.scene.roots.tree(SceneRoot::Scratchpads));
        view->setOnActiveWorkspace(false);
        view->setNodeEnabled(false);
      }
      pad.workspace.reset();
    }
  }

  DesktopOutput* ScratchpadManager::restoreOutputFor(const View* view) const {
    return contains(view) ? m_returns.outputOf(view->attachment().root()) : nullptr;
  }

  bool ScratchpadManager::moveToScratchpad(View* view, std::string_view name, DesktopOutput* invokingOutput) {
    return admit(view, name, invokingOutput, Admission::Interactive, {});
  }

  bool ScratchpadManager::assignAutomatic(
      View* view, std::string_view name, DesktopOutput* placementOutput, const AutomaticAdmission& options
  ) {
    return admit(view, name, placementOutput, Admission::Automatic, options);
  }

  bool ScratchpadManager::assignFromParent(View* view, const View* parent, const AutomaticAdmission& options) {
    const std::string name(m_roster.padOf(parent));
    const Scratchpad* pad = m_pads.find(name);
    if (view == nullptr
        || view == parent
        || view->attachment().attached()
        || pad == nullptr
        || !parent->mapped()
        || !parent->onActiveWorkspace()
        || !pad->visible
        || pad->output == nullptr) {
      return false;
    }
    return admit(view, name, pad->output, Admission::Automatic, options);
  }

  bool ScratchpadManager::admit(
      View* view, std::string_view name, DesktopOutput* invokingOutput, Admission admission,
      const AutomaticAdmission& options
  ) {
    assert(view == nullptr || !view->attachment().attached());
    Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || invokingOutput == nullptr || view == nullptr || !view->mapped()) {
      return false;
    }
    const std::string previousName(m_roster.padOf(view));
    const bool transferring = !previousName.empty();
    if (transferring && admission == Admission::Interactive) {
      return false;
    }
    const bool wasActivated = view->activation().activated();
    DesktopOutput* sourceOutput = options.focusOrigin != nullptr ? options.focusOrigin : view->currentOutput();
    // Read before the member joins the pad, whose output then resolves the window's own.
    const DesktopOutput* arrivalOutput = view->currentOutput();
    Scratchpad* previous = m_pads.find(previousName);
    // Set when the window leaving another scratchpad was the one that scratchpad showed on its own.
    bool leftPreviousSolo = false;

    if (transferring) {
      if (options.updateRestoreLocation) {
        m_returns.remember(view, options.restoreOutput, options.restoreWorkspace);
      }
      if (options.restoreTiled) {
        m_returns.setTiled(view, *options.restoreTiled);
      }
      if (previous == pad) {
        if (!pad->visible && pad->output != invokingOutput) {
          movePad(*pad, invokingOutput, PadMove::Requested);
        }
        return true;
      }
      m_focus.leaving(view, previousName);
      if (previous != nullptr && previous->solo == view) {
        previous->solo = nullptr;
        leftPreviousSolo = true;
      }
      m_roster.reassign(view, name);
      m_away.reassign(view, name);
    }

    if (!pad->visible || pad->output == nullptr) {
      movePad(*pad, invokingOutput, PadMove::Requested);
    }
    if (pad->output == nullptr || pad->workspace == nullptr) {
      return false;
    }

    if (!transferring) {
      m_returns.remember(
          view, options.restoreOutput,
          options.restoreWorkspace != nullptr ? options.restoreWorkspace : view->workspace()
      );
      m_returns.setTiled(view, options.restoreTiled.value_or(view->placement().tiled()));
    }
    if (view->role().scheduledFullscreen() || view->role().currentFullscreen()) {
      view->fullscreen().toggle();
    }
    if (view->placement().pinned()) {
      view->placement().togglePinned();
    }
    if (view->maximize().toEdges()) {
      view->maximize().setToEdges(false, false);
    }
    // A tile floats while its layout still holds it, so the column's width and maximize state survive for its return.
    if (view->placement().tiled() && pad->workspace->layoutMode() == LayoutMode::Stacking) {
      view->placement().floatForStacking();
    }
    if (!transferring) {
      m_roster.add(*view, name);
    }
    view->moveToWorkspace(pad->workspace.get());
    if (!view->placement().tiled()) {
      // Settle at the float target, not wherever the float animation started.
      const int settledX = view->motion().targetX();
      const int settledY = view->motion().targetY();
      view->motion().cancel();
      view->motion().setPosition(settledX, settledY);
    }
    // An interactive admission is the only shape that needs this: a window still opening is placed afterwards by
    // View::handleMap against the pad's output, and a rule admission is followed by its own summon back to the rule's
    // output, so remapping either would scale or clamp the window twice.
    if (admission == Admission::Interactive && arrivalOutput != nullptr && arrivalOutput != pad->output) {
      remapScratchpadWindow(
          *view, usableAreaOf(m_context.scene.outputs, arrivalOutput),
          usableAreaOf(m_context.scene.outputs, pad->output), keepsProportions(name)
      );
    }
    view->setInScratchpad(true);
    pad->spawnDeadline = {};
    // A pad showing one window shows a window the user moves in, in place of the others; a dialog brings the member it
    // belongs to. A dialog that joins with its parent automatically shows alongside it instead.
    if (pad->solo != nullptr && admission == Admission::Interactive) {
      pad->solo = m_roster.memberFor(view, name);
    }
    setVisible(*pad, pad->visible, admission == Admission::Interactive);
    // Without its shown window, a scratchpad showing one window hides rather than revealing all the others.
    if (previous != nullptr && (leftPreviousSolo || m_roster.empty(previousName))) {
      setVisible(*previous, false, admission == Admission::Interactive);
    }
    view->notifyOutputScale();
    pad->output->presentationChanged();
    m_context.session.events.changed(StateEvent::Windows);
    // A focused window that ends up off screen gives up focus: its scratchpad may be hidden, or may show another
    // window on its own.
    if (admission == Admission::Interactive || (wasActivated && !pad->presents(view))) {
      m_context.focus.refocus(sourceOutput);
    }
    return true;
  }

  void ScratchpadManager::setVisible(Scratchpad& pad, bool visible, bool animateTransition) {
    pad.visible = visible;
    if (visible) {
      m_focus.shown(pad.name);
    } else {
      pad.solo = nullptr;
      pad.active = false;
    }
    const bool animate = animateTransition && pad.output != nullptr && scratchpadAnimationsEnabled();
    m_pads.retargetFade(pad, animateTransition);

    for (View* view : m_roster.windows(pad.name)) {
      const bool presented = pad.presents(view);
      view->setOnActiveWorkspace(presented);
      // Hidden scratchpad windows remain assigned to their pad's output for
      // foreign-toplevel consumers, just like windows on inactive
      // workspaces. Moving the pad to no output still clears that
      // membership through movePad().
      view->foreign().setOutput(pad.output);
      if (!presented) {
        m_fades.hide(*view, animate);
        continue;
      }
      // A show never reframes a member: the floating margin keeps a window grabbable wherever it was left, and a pad
      // that changes output remaps its members in movePad().
      view->motion().cancel();
      view->setNodeEnabled(true);
      m_fades.show(*view, animate);
      if (pad.workspace != nullptr) {
        pad.workspace->projection().sync(view);
      }
    }
    if (visible && pad.workspace != nullptr) {
      pad.workspace->markArrange(false);
    }
    m_pads.updateBackdrop(pad.output);
    updateStacking();
  }

  void ScratchpadManager::clearOutputFor(const Scratchpad& pad, const DesktopOutput* output) {
    for (auto& [name, other] : m_pads.all()) {
      if (&other != &pad && other.visible && other.output == output) {
        setVisible(other, false);
        return;
      }
    }
  }

  void ScratchpadManager::movePad(Scratchpad& pad, DesktopOutput* output, PadMove move, View* alreadyPositioned) {
    if (move == PadMove::Requested) {
      m_away.forget(pad.name);
    }
    DesktopOutput* previous = pad.output;
    if (previous == output) {
      refreshOutputGeometry(output);
      return;
    }
    if (pad.visible && output != nullptr) {
      clearOutputFor(pad, output);
    }

    const wlr_box from = pad.usableArea.value_or(usableAreaOf(m_context.scene.outputs, previous));
    const wlr_box to = usableAreaOf(m_context.scene.outputs, output);
    pad.output = output;
    // Retain the size basis while every output is absent.
    if (to.width > 0 && to.height > 0) {
      pad.usableArea = to;
    }
    syncWorkspace(pad);

    for (View* view : m_roster.windows(pad.name)) {
      // A pad with no output keeps the last area it was sized against, so members land on the output that replaces it
      // instead of keeping coordinates that belong to the dead one.
      remapScratchpadWindow(*view, from, to, keepsProportions(pad.name), view != alreadyPositioned);

      if (pad.presents(view)) {
        view->setOnActiveWorkspace(true);
        m_fades.forget(view);
        // A member a single-window scratchpad was not showing is still faded out; showing it here fades it back in.
        view->fade().cancel();
        view->setNodeEnabled(true);
        if (view != alreadyPositioned && pad.workspace != nullptr) {
          pad.workspace->projection().sync(view);
        }
      } else if (pad.visible) {
        m_fades.hide(*view, false);
        view->setOnActiveWorkspace(false);
      }
      // setOnActiveWorkspace() resolves workspace-less views through the
      // preferred output, which need not be this pad's destination during
      // hotplug restoration. Apply the manager-owned assignment last.
      view->foreign().setOutput(output);
      if (view->mapped()) {
        view->notifyOutputScale();
      }
    }
    if (pad.workspace != nullptr) {
      pad.workspace->markArrange(false);
    }

    m_pads.updateBackdrop(previous);
    m_pads.retargetFade(pad);
    for (DesktopOutput* changed : {previous, output}) {
      if (changed != nullptr) {
        changed->presentationChanged();
      }
    }
    m_context.session.events.changed(StateEvent::Windows);
  }

  void ScratchpadManager::refreshOutputGeometry(DesktopOutput* output) {
    const wlr_box area = usableAreaOf(m_context.scene.outputs, output);
    if (area.width <= 0 || area.height <= 0) {
      return;
    }
    bool geometryChanged = false;
    bool movedWindow = false;
    for (auto& [name, pad] : m_pads.all()) {
      if (pad.output != output) {
        continue;
      }
      if (pad.workspace != nullptr) {
        pad.workspace->markArrange(false);
      }
      const wlr_box previous = std::exchange(pad.usableArea, area).value_or(area);
      if (sameBox(previous, area)) {
        continue;
      }
      geometryChanged = true;
      for (View* view : m_roster.windows(name)) {
        if (m_context.hold.moves(view)) {
          continue;
        }
        remapScratchpadWindow(*view, previous, area, false);
        if (pad.workspace != nullptr) {
          pad.workspace->projection().sync(view);
        }
        movedWindow = true;
      }
    }
    if (geometryChanged) {
      m_pads.updateBackdrop(output);
    }
    if (movedWindow) {
      m_context.session.events.changed(StateEvent::Windows);
    }
  }

  void ScratchpadManager::updateStacking() {
    m_pads.updateStacking([this](const DesktopOutput* output) { return windowsFadeOn(output); });
  }

  void ScratchpadManager::releaseOutput(DesktopOutput* output) {
    for (auto& [name, pad] : m_pads.all()) {
      if (pad.output == output) {
        movePad(pad, nullptr, PadMove::Displaced);
      }
    }
    m_pads.releaseBackdrop(*output);
  }

  void ScratchpadManager::applyConfig() {
    const bool animate = scratchpadAnimationsEnabled();
    for (auto& [name, pad] : m_pads.all()) {
      if (!animate) {
        pad.fade.snap(pad.visible && pad.output != nullptr ? 1.0 : 0.0);
        for (View* view : m_roster.windows(name)) {
          if (pad.presents(view)) {
            m_fades.show(*view, false);
            view->setNodeEnabled(true);
          } else {
            m_fades.hide(*view, false);
          }
        }
      }
      m_pads.updateBackdrop(pad.output);
    }
  }

  bool ScratchpadManager::summon(std::string_view name, DesktopOutput* invokingOutput, View* member) {
    Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || invokingOutput == nullptr || m_context.overviewActive()) {
      return false;
    }
    // A pad showing one window shows the member asked for instead; a dialog shows with the member it belongs to.
    member = m_roster.memberFor(member, name);
    if (member != nullptr && pad->solo != nullptr && pad->solo != member) {
      pad->solo = member;
      if (pad->output == invokingOutput) {
        setVisible(*pad, true);
        return true;
      }
    }
    if (pad->visible && pad->output == invokingOutput) {
      return true;
    }
    clearOutputFor(*pad, invokingOutput);
    if (pad->output != invokingOutput) {
      movePad(*pad, invokingOutput, PadMove::Requested);
    }
    if (!pad->visible) {
      setVisible(*pad, true);
    }
    return true;
  }

  bool ScratchpadManager::toggle(std::string_view name, DesktopOutput* invokingOutput) {
    Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || invokingOutput == nullptr || m_context.overviewActive()) {
      return false;
    }
    const ScratchpadConfig* definition = scratchpadDefinition(name);
    const bool empty = m_roster.empty(name);
    // An empty pad that keeps launches out and has nothing to launch has nothing to show, so it only closes.
    const bool nothingToShow =
        empty && definition != nullptr && !definition->captureLaunches && definition->spawnWhenEmpty.empty();
    if (pad->visible && (pad->output == invokingOutput || nothingToShow)) {
      const bool onInvokingOutput = pad->output == invokingOutput;
      setVisible(*pad, false);
      if (onInvokingOutput) {
        m_context.focus.refocus(invokingOutput);
      }
      return true;
    }
    if (nothingToShow || !summon(name, invokingOutput)) {
      return false;
    }
    pad->active = true;
    refocusActive(invokingOutput);
    const auto now = std::chrono::steady_clock::now();
    if (m_roster.empty(name)
        && now >= pad->spawnDeadline
        && definition != nullptr
        && !definition->spawnWhenEmpty.empty()) {
      pad->spawnDeadline = now + kSpawnTimeout;
      m_hooks.launch(definition->spawnWhenEmpty.c_str(), name);
    }
    return true;
  }

  bool ScratchpadManager::dismissOn(DesktopOutput* output) {
    Scratchpad* pad = m_pads.shownOn(output);
    if (pad != nullptr) {
      setVisible(*pad, false);
    }
    return pad != nullptr;
  }

  bool ScratchpadManager::focusOn(DesktopOutput* output) {
    Scratchpad* pad = m_pads.shownOn(output);
    if (pad == nullptr) {
      return false;
    }
    pad->active = true;
    return refocusActive(output);
  }

  bool ScratchpadManager::refocusActive(DesktopOutput* output) {
    const std::string_view name = m_pads.activeOn(output);
    if (name.empty()) {
      return false;
    }
    if (m_context.session.state.hidden()) {
      return true;
    }
    if (View* view = focused(name)) {
      if (!view->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
        return false;
      }
      m_context.focus.focusView(view, FocusReason::Refocus);
    } else if (m_context.desktop.layers.exclusiveKeyboard() != nullptr) {
      m_context.focus.refocus();
    } else {
      m_context.focus.clearKeyboardFocus();
    }
    return true;
  }

  void ScratchpadManager::hideAll() {
    m_hiddenByHideAll.clear();
    for (auto& [name, pad] : m_pads.all()) {
      if (pad.visible) {
        m_hiddenByHideAll.push_back({.name = name, .solo = pad.solo, .active = pad.active});
        setVisible(pad, false);
      }
    }
  }

  void ScratchpadManager::restoreHidden() {
    for (const HiddenPad& hidden : std::exchange(m_hiddenByHideAll, {})) {
      Scratchpad* pad = m_pads.find(hidden.name);
      // A pad shown meanwhile, moved off every output, or emptied stays as it is.
      if (pad == nullptr || pad->visible || pad->output == nullptr || m_roster.empty(hidden.name)) {
        continue;
      }
      // The window the pad showed alone may have left it meanwhile; the pointer is only compared, never followed.
      const bool soloStayed = std::ranges::contains(m_roster.windows(hidden.name), hidden.solo);
      pad->solo = soloStayed ? hidden.solo : nullptr;
      pad->active = hidden.active;
      setVisible(*pad, true);
    }
  }

  View* ScratchpadManager::focused(std::string_view name) const {
    const Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || !pad->visible || pad->output == nullptr) {
      return nullptr;
    }
    if (View* last = m_focus.last(name);
        last != nullptr && m_roster.padOf(last) == name && last->mapped() && pad->presents(last)) {
      return last;
    }
    if (pad->solo != nullptr) {
      return pad->solo;
    }
    const std::vector<View*> windows = m_roster.windows(name);
    const auto mapped = std::ranges::find_if(windows, &View::mapped);
    return mapped != windows.end() ? *mapped : nullptr;
  }

  bool ScratchpadManager::hasFocus(std::string_view name) const {
    return m_focus.seat() != nullptr && focused(name) != nullptr && m_roster.padOf(m_focus.seat()) == name;
  }

  View* ScratchpadManager::focusedOn(const DesktopOutput* output) const {
    View* view = m_focus.seat();
    return output != nullptr
            && view != nullptr
            && view->mapped()
            && view->attachment().inputDelegate()->role().acceptsKeyboardFocus()
            && view->onActiveWorkspace()
            && outputFor(view) == output
        ? view
        : nullptr;
  }

  void ScratchpadManager::noteFocus(View* view) {
    m_focus.clearSeat();
    if (Scratchpad* pad = m_pads.find(m_roster.padOf(view))) {
      m_focus.noteSeat(view, pad->name);
      pad->active = true;
      return;
    }
    if (view != nullptr) {
      // Focus that leaves for a window behind a modal scratchpad takes the scratchpad away with it.
      if (!view->placement().pinned() && m_pads.modalOn(view->currentOutput())) {
        dismissOn(view->currentOutput());
      }
      m_pads.deactivateOn(view->currentOutput());
    }
  }

  void ScratchpadManager::finishMove(View* view, DesktopOutput* output) {
    Scratchpad* pad = m_pads.find(m_roster.padOf(view));
    if (pad == nullptr) {
      return;
    }
    if (output != nullptr && pad->output != output) {
      movePad(*pad, output, PadMove::Requested, view);
    }
    view->drag().restoreHome();
  }

  bool ScratchpadManager::focusNext(std::string_view name) {
    const Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || !pad->visible || pad->output == nullptr) {
      return false;
    }
    std::vector<View*> views = m_roster.windows(name);
    // Only windows on screen: a pad showing one window keeps focus on it.
    std::erase_if(views, [pad](View* view) {
      return !view->mapped()
          || !view->attachment().inputDelegate()->role().acceptsKeyboardFocus()
          || !pad->presents(view);
    });
    if (views.empty()) {
      return false;
    }
    const auto current = std::ranges::find(views, focused(name));
    View* target = current == views.end() || std::next(current) == views.end() ? views.front() : *std::next(current);
    m_context.focus.focusView(target, FocusReason::Directional);
    return true;
  }

  bool ScratchpadManager::showStep(std::string_view name, int direction, DesktopOutput* invokingOutput) {
    Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr
        || invokingOutput == nullptr
        || (direction != -1 && direction != 1)
        || m_context.overviewActive()) {
      return false;
    }
    if (m_roster.empty(name)) {
      // An empty pad behaves as toggle does: it may launch its spawn_when_empty command.
      return toggle(name, invokingOutput);
    }
    const std::vector<View*> steps = m_roster.members(name);
    if (steps.empty()) {
      return false;
    }
    // A focused or remembered dialog stands for the member it belongs to.
    if (pad->visible && pad->output == invokingOutput) {
      // Step from the window on show, or from the focused one when every window shows.
      return showOnly(*pad, stepFrom(steps, m_roster.memberFor(focused(name), name), direction), invokingOutput);
    }
    View* remembered = m_roster.memberFor(m_focus.last(name), name);
    return showOnly(*pad, std::ranges::contains(steps, remembered) ? remembered : steps.front(), invokingOutput);
  }

  bool
  ScratchpadManager::cycle(std::string_view name, int direction, DesktopOutput* invokingOutput, const View* focus) {
    Scratchpad* pad = m_pads.find(name);
    if (pad == nullptr || invokingOutput == nullptr || m_context.overviewActive()) {
      return false;
    }
    if (m_roster.empty(name)) {
      return toggle(name, invokingOutput);
    }
    if (pad->visible) {
      // With no window holding the keyboard, as under a layer surface or the lock, there is nothing to take focus back
      // from, so a pad shown here hides as toggle does.
      if (focus != nullptr ? nameFor(focus) == name : pad->output == invokingOutput) {
        setVisible(*pad, false);
        m_focus.hiddenByCycle(name);
        m_context.focus.refocus(pad->output);
        return true;
      }
      // Shown without focus, here or on another output: bring it here as it is and focus its window.
      if (!summon(name, invokingOutput)) {
        return false;
      }
      pad->active = true;
      refocusActive(invokingOutput);
      return true;
    }
    const std::vector<View*> steps = m_roster.members(name);
    return !steps.empty() && showOnly(*pad, m_focus.cycleTarget(name, steps, direction), invokingOutput);
  }

  bool ScratchpadManager::showOnly(Scratchpad& pad, View* member, DesktopOutput* invokingOutput) {
    pad.solo = member;
    if (pad.visible && pad.output == invokingOutput) {
      setVisible(pad, true);
    } else if (!summon(pad.name, invokingOutput)) {
      pad.solo = nullptr;
      return false;
    }
    m_context.focus.focusView(member);
    return true;
  }

  bool ScratchpadManager::restoreView(View* view, DesktopOutput* fallback, bool focus, Workspace* target) {
    const std::string name(m_roster.padOf(view));
    if (name.empty()) {
      return false;
    }
    Scratchpad* pad = m_pads.find(name);
    DesktopOutput* padOutput = pad != nullptr ? pad->output : fallback;
    const bool wasSolo = pad != nullptr && pad->solo == view;
    m_focus.removed(view, name);
    m_roster.remove(view);
    m_away.forgetWindow(view);
    m_fades.forget(view);

    // A hidden pad leaves its windows transparent even after the fade ends (scratchpad/named).
    view->fade().cancel();
    view->setInScratchpad(false);
    const ScratchpadReturns::Destination to = m_returns.take(view, target, padOutput);
    view->moveToWorkspace(to.workspace, false);
    if (to.displacedFrom && !view->displacedHome()) {
      view->markDisplaced(DisplacedHome::at(to.displacedFrom));
      m_displacement.scheduleRestore();
    }
    if (to.tiled) {
      view->placement().setFloating(false, false);
      // A tiling scratchpad can return a view that is already tiled, so setFloating need not attach it.
      if (to.workspace != nullptr) {
        to.workspace->layoutAttach(view);
      }
    } else {
      view->placement().setFloating(true, false);
      if (to.output != nullptr && to.output != padOutput) {
        const wlr_box area = to.output->usableArea();
        if (area.width > 0 && area.height > 0) {
          const int width = view->role().currentSize().width;
          const int height = view->role().currentSize().height;
          view->motion().setPosition(
              std::clamp(view->motion().layoutX(), area.x, area.x + std::max(0, area.width - width)),
              std::clamp(view->motion().layoutY(), area.y, area.y + std::max(0, area.height - height))
          );
        }
      }
    }
    if (to.workspace != nullptr) {
      to.workspace->exitFullscreenForIncomingView(view);
      to.workspace->projection().sync(view);
    }

    // Without its shown window, a pad showing one window hides rather than revealing all the others.
    if (pad != nullptr && pad->visible && (wasSolo || m_roster.empty(name))) {
      setVisible(*pad, false);
    }
    if (padOutput != nullptr) {
      padOutput->presentationChanged();
    }
    if (focus) {
      m_context.focus.focusView(view);
    }
    return true;
  }

  void ScratchpadManager::finishRestoreTransition(View& view) const {
    if (view.workspace() != nullptr
        && view.mapped()
        && view.onActiveWorkspace()
        && !view.tabHidden()
        && !view.minimize().minimized()
        && !m_context.overviewActive()
        && scratchpadAnimationsEnabled()) {
      const auto& animation = config().animation.scratchpad;
      view.fade().beginScratchpadRestore(animation.durationMs, animation.curve);
    } else {
      view.fade().cancel();
    }
  }

  bool ScratchpadManager::restoreFocused(std::string_view name) {
    View* view = focused(name);
    if (view == nullptr || !restoreView(view, m_pads.find(name)->output, true)) {
      return false;
    }
    // After the focus, which activates the window's saved workspace.
    finishRestoreTransition(*view);
    return true;
  }

  bool ScratchpadManager::restoreToWorkspace(View* view, Workspace* workspace) {
    if (workspace == nullptr || !restoreView(view, outputFor(view), false, workspace)) {
      return false;
    }
    finishRestoreTransition(*view);
    return true;
  }

  void ScratchpadManager::remove(View* view) {
    const std::string name(m_roster.padOf(view));
    if (name.empty()) {
      return;
    }
    Scratchpad* pad = m_pads.find(name);
    view->setInScratchpad(false);
    m_focus.removed(view, name);
    m_fades.forget(view);
    m_returns.forget(view);
    m_away.forgetWindow(view);
    m_roster.remove(view);
    if (pad == nullptr) {
      return;
    }
    // Without its shown window, a pad showing one window hides rather than revealing all the others.
    if (pad->visible && pad->solo == view) {
      setVisible(*pad, false);
    }
    // A hide_when_empty pad hides once its last member leaves, handing that member's keyboard focus back.
    const ScratchpadConfig* definition = scratchpadDefinition(name);
    if (pad->visible && definition != nullptr && definition->hideWhenEmpty && m_roster.empty(name)) {
      const bool heldFocus = View::fromSurface(m_context.session.seat.surface()) == view;
      setVisible(*pad, false);
      if (heldFocus) {
        m_context.focus.refocus(pad->output);
      }
    }
  }

  void ScratchpadManager::moveOutput(DesktopOutput* from, DesktopOutput* to) {
    if (from == to) {
      return;
    }
    for (auto& [name, pad] : m_pads.all()) {
      if (pad.output != from) {
        continue;
      }
      if (from != nullptr) {
        m_away.remember(name, *from, m_roster.windows(name));
      }
      movePad(pad, to, PadMove::Displaced);
    }
  }

  void ScratchpadManager::reconcileConfig() {
    const std::set<std::string, std::less<>> desired = configuredPads();
    bool refocusNeeded = false;
    std::vector<DesktopOutput*> releasedOutputs;
    for (auto entry = m_pads.all().begin(); entry != m_pads.all().end();) {
      Scratchpad& pad = entry->second;
      if (desired.contains(pad.name)) {
        ++entry;
        continue;
      }
      DesktopOutput* output = pad.output;
      if (pad.visible) {
        setVisible(pad, false, false);
        refocusNeeded = true;
      }
      if (output != nullptr) {
        releasedOutputs.push_back(output);
      }
      const std::vector<View*> views = m_roster.windows(pad.name);
      if (std::ranges::any_of(views, [this](const View* view) { return m_context.hold.moves(view); })) {
        m_hooks.abandonGrab();
      }
      for (View* view : views) {
        refocusNeeded = restoreView(view, output, false) || refocusNeeded;
      }
      m_focus.forgetPad(pad.name);
      m_away.forget(pad.name);
      entry = m_pads.all().erase(entry);
    }
    m_pads.add(desired);
    m_pads.refreshLayouts();
    // The fade follows any shown pad; only a modal pad turns it into a backdrop.
    for (auto& [name, pad] : m_pads.all()) {
      m_pads.retargetFade(pad);
    }
    // A removed pad may have been the only one on its output, so its dim/blur needs settling without it.
    for (DesktopOutput* output : releasedOutputs) {
      m_pads.updateBackdrop(output);
    }
    // A pad that turned modal does not stay up over the window behind it that has focus.
    if (View* view = View::fromSurface(m_context.session.seat.surface()); view != nullptr && !contains(view)) {
      noteFocus(view);
    }
    if (refocusNeeded) {
      m_context.focus.refocus();
    }
  }

  size_t ScratchpadManager::restoreDisplaced(DesktopOutput* fallback) {
    if (fallback == nullptr) {
      return 0;
    }
    size_t restored = 0;
    for (auto& [name, pad] : m_pads.all()) {
      const std::string_view homeName = m_away.homeOf(name);
      DesktopOutput* home = homeName.empty() ? nullptr : m_context.scene.outputs.named(homeName);
      DesktopOutput* target = home == nullptr && pad.output == nullptr ? fallback : home;
      if (target == nullptr) {
        continue;
      }
      if (target != pad.output) {
        movePad(pad, target, PadMove::Displaced);
        restored += m_roster.windows(name).size();
      }
      if (home != nullptr) {
        for (View* view : m_away.settle(name, *home)) {
          if (pad.visible && pad.workspace != nullptr) {
            pad.workspace->projection().sync(view);
          }
        }
      }
    }
    return restored;
  }

} // namespace umbriel
