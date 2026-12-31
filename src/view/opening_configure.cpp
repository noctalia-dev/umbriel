#include "view/opening_configure.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "config/resolve_rules.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/rule_destination.h"
#include "view/size_hints.h"
#include "view/view.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#endif
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace umbriel {

  OpeningConfigure::OpeningConfigure(
      View& view, const OpeningDestinations& destinations,
      const std::function<bool(const wlr_xdg_toplevel*)>& dragCarries
  )
      : m_view(view), m_outputs(destinations.outputs), m_workspaces(destinations.workspaces),
        m_scratchpads(destinations.scratchpads), m_dragCarries(dragCarries) {}

  std::array<int, 2> OpeningConfigure::takeFloatingSize() { return std::exchange(m_floatingSize, {}); }

  OpeningConfigure::Destination OpeningConfigure::resolveDestination(const ResolvedWindowRule& rule) const {
    const OpeningPlacement& opening = m_view.opening();
    const std::string_view scratchpad = opening.scratchpadFor(rule);
    Destination destination{.scratchpad = !scratchpad.empty() && m_scratchpads.pads().find(scratchpad) != nullptr};
    // A pad that has never had an output has no workspace yet, so its window opens floating until the pad arranges
    // it.
    Workspace* padWorkspace = destination.scratchpad ? m_scratchpads.pads().workspaceOf(scratchpad) : nullptr;
    destination.tiled = !m_dragCarries(m_view.role().toplevel())
        && !m_view.role().passiveUtility()
        && (!destination.scratchpad || padWorkspace != nullptr)
        && !rule.defaultPinned.value_or(false)
        && (rule.defaultFloating ? !*rule.defaultFloating : opening.looksTiled());

    // Resolve the workspace this view will attach to, so the output and layout that will actually arrange it are the
    // ones that size the first configure.
    destination.workspace = padWorkspace;
    if (destination.workspace == nullptr && !opening.overriddenBy(rule)) {
      destination.workspace = m_view.ownWorkspace() != nullptr ? m_view.ownWorkspace() : opening.launchWorkspace();
    }
    DesktopOutput* preferred = opening.preferredOutput(rule);
    WorkspaceGroup* group = destination.workspace != nullptr
        ? destination.workspace->group()
        : ruleWorkspaceGroup(
              m_workspaces, m_outputs, rule, preferred != nullptr ? m_workspaces.groupOn(preferred) : nullptr
          );
    if (destination.workspace == nullptr) {
      destination.workspace = ruleWorkspace(m_workspaces, group, rule);
    }
    destination.output = group != nullptr ? group->output() : preferred;
    if (destination.scratchpad) {
      destination.output = m_scratchpads.pads().presentationOutput(scratchpad, destination.output);
    }

    const LayoutMode mode =
        destination.workspace != nullptr ? destination.workspace->layoutMode() : resolveGlobalLayout(config()).mode;
    destination.tiled = destination.tiled && mode != LayoutMode::Stacking;
    return destination;
  }

  bool OpeningConfigure::applyAloneRules(ResolvedWindowRule& rule, const Destination& destination) {
    // A window that opens in the only tiled column is configured in its `match.is_alone` state right away, instead
    // of showing one frame at the size its not-alone rules give it. Alone-ness depends on the workspace those rules
    // select, so this is a second pass, and it overrides only the settings the alone effect owns. Fullscreen and
    // maximize-to-edges still need this window to be the only tile in that column. A state that neither the client
    // nor the not-alone rules asked for is recorded as the alone rules' own, for map to hand to that effect.
    if (!destination.tiled) {
      return false;
    }
    Workspace* target = destination.workspace;
    ResolvedWindowRule alone = m_view.rules().resolveWithAlone(true, m_view.opening().predictedOutput(rule));
    if (target != nullptr
        && !target->occupancy().wouldBeAlone(
            &m_view, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
        )) {
      return false;
    }
    const bool soleTiled = target == nullptr || target->occupancy().onlyTile(&m_view);
    if (!soleTiled) {
      alone.defaultFullscreen.reset();
      alone.defaultMaximizeToEdges.reset();
    }
    const bool seedFullscreen = alone.defaultFullscreen.value_or(false) && !rule.defaultFullscreen.value_or(false);
    const bool seedMaximizeToEdges =
        alone.defaultMaximizeToEdges.value_or(false) && !rule.defaultMaximizeToEdges.value_or(false);
    const bool seedMaximized =
        (alone.defaultMaximize.value_or(false) && !m_view.opening().parented() && !rule.defaultMaximize.value_or(false))
        || seedMaximizeToEdges;
    // A client's restored maximize flag only blocks alone ownership when we honor it. Otherwise alone seeds as
    // usual and the restore is ignored (and consumed after map if the client re-asserts it).
    const bool clientOwnsRestoredMaximize =
        config().general.honorRestoredMaximize && m_view.role().requestedMaximized();
    if (!m_view.role().requestedFullscreen()) {
      if (seedFullscreen) {
        m_view.alone().seedOpening(AloneEffects::Seed::Fullscreen);
      } else if (seedMaximized && !clientOwnsRestoredMaximize) {
        m_view.alone().seedOpening(
            seedMaximizeToEdges ? AloneEffects::Seed::MaximizeToEdges : AloneEffects::Seed::Maximize
        );
      }
    }
    if (soleTiled) {
      rule.defaultFullscreen = alone.defaultFullscreen;
      rule.defaultMaximizeToEdges = alone.defaultMaximizeToEdges;
    }
    rule.defaultMaximize = alone.defaultMaximize;
    rule.defaultScrollingExtentPx = alone.defaultScrollingExtentPx;
    rule.defaultScrollingExtent = alone.defaultScrollingExtent;
    rule.defaultScrollingColumn = alone.defaultScrollingColumn;
    rule.defaultScrollingColumnOrder = alone.defaultScrollingColumnOrder;
    return true;
  }

  OpeningConfigure::States OpeningConfigure::resolveStates(
      const ResolvedWindowRule& rule, const Destination& destination, const WindowRuleState& state
  ) const {
    const Workspace* target = destination.workspace;
    States states;
    const bool clientFullscreen = !destination.scratchpad && m_view.role().requestedFullscreen();
    if (clientFullscreen && !rule.defaultFullscreen.value_or(false)) {
      states.windowedFullscreen = m_view.opening().resolveRules(state).windowedFullscreen.value_or(false);
    }
    states.fullscreen = (clientFullscreen && !states.windowedFullscreen) || rule.defaultFullscreen.value_or(false);
    // Dwindle and Master refuse a maximize to a tile opening without focus over the focused tile, so its first
    // configure must not ask for one.
    if (destination.tiled
        && target != nullptr
        && !rule.defaultFocused.value_or(true)
        && target->cover().refusesUnfocused()) {
      return states;
    }
    const bool ruleToEdges = rule.defaultMaximizeToEdges.value_or(false);
    if (destination.scratchpad) {
      states.maximizedToEdges = !states.fullscreen && ruleToEdges;
      states.maximized = states.maximizedToEdges;
      return states;
    }
    const bool restored = config().general.honorRestoredMaximize && m_view.role().requestedMaximized();
    const bool layoutToEdges =
        (target != nullptr ? target->layoutConfig().clientMaximize : config().layout.clientMaximize)
        == ClientMaximize::Edges;
    states.maximizedToEdges = ruleToEdges || (restored && layoutToEdges);
    states.maximized =
        (!m_view.opening().parented() && rule.defaultMaximize.value_or(false)) || states.maximizedToEdges || restored;
    return states;
  }

  void OpeningConfigure::configureFullscreen(const Destination& destination, bool reconfigure) {
    if (reconfigure && m_view.role().toplevel() != nullptr) {
      // A late XDG request must save the pending floating size before replacing it with the output size.
      m_view.fullscreen().set(true);
    } else {
      // An X11 request before the first buffer is too early to configure; the role preserves it until map.
      m_view.fullscreen().setState(true);
    }
    wlr_box fullArea{};
    if (wlr_output* output = destination.output != nullptr ? destination.output->wlr() : m_outputs.preferredWlr();
        output != nullptr) {
      wlr_output_layout_get_box(m_outputs.layout(), output, &fullArea);
    }
    if (fullArea.width > 0 && fullArea.height > 0) {
      m_view.role().configureSize(fullArea.width, fullArea.height);
    }
  }

  void OpeningConfigure::configureTiled(
      const ResolvedWindowRule& rule, const Destination& destination, const States& states
  ) {
    Workspace* target = destination.workspace;
    const wlr_box usable = m_view.opening().usableArea(destination.output);

    // No workspace yet (no output, or none active): fall back to a throwaway layout built from the global config,
    // so the sizing rule stays the layout's either way.
    const ResolvedLayoutConfig globalConfig =
        target != nullptr ? ResolvedLayoutConfig{} : resolveGlobalLayout(config());
    std::unique_ptr<Layout> fallbackLayout;
    if (target == nullptr) {
      fallbackLayout = createLayout(globalConfig.mode);
      fallbackLayout->setConfig(&globalConfig);
    }
    const Layout& layout = target != nullptr ? target->layout() : *fallbackLayout;
    const wlr_box tiledArea = target != nullptr ? target->tiledArea() : applyLayoutStruts(usable, globalConfig.struts);

    Layout::InitialSize initial;
    const std::optional<Layout::InitialSize> namedScrollingColumnInitial =
        target != nullptr && rule.defaultScrollingColumn
        ? target->namedColumns().initialSize(
              &m_view, tiledArea, *rule.defaultScrollingColumn, rule.defaultScrollingColumnOrder, states.maximized
          )
        : std::nullopt;
    if (states.maximizedToEdges) {
      initial = {.width = usable.width, .height = usable.height};
    } else if (namedScrollingColumnInitial) {
      initial = *namedScrollingColumnInitial;
    } else if (states.maximized && target != nullptr) {
      initial = target->initialMaximizedSize(&m_view, tiledArea);
    } else {
      initial = layout.initialSize(
          tiledArea, states.maximized, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx,
          target != nullptr ? target->focusedView() : nullptr
      );
    }
    const ResolvedLayoutConfig& openingLayout = target != nullptr ? target->layoutConfig() : globalConfig;
    const bool opensTabbed = openingLayout.tabs.defaultDisplay == ColumnDisplay::Tabbed
        || rule.defaultColumnDisplay.value_or(ColumnDisplay::Normal) == ColumnDisplay::Tabbed;
    // A height of 0 leaves the choice to the client.
    if (initial.height > 0 && !states.maximizedToEdges && !opensTabbed) {
      initial.height = std::max(1, initial.height - m_view.chrome().ruledTitleBarHeight(rule));
    }
    const SizeHints hints = m_view.role().sizeHints();
    const int width =
        (initial.width > 0 && !states.maximizedToEdges) ? clampWidth(initial.width, hints) : initial.width;
    const int height =
        (initial.height > 0 && !states.maximizedToEdges) ? clampHeight(initial.height, hints) : initial.height;
    m_view.role().configureSize(width, height);
    if (states.maximized) {
      m_view.maximize().setState(true);
    }

    // The target usable area is known only at the first float transition.
    m_view.floatingGeometry().setDefaults(rule);
  }

  void OpeningConfigure::configureFloating(
      const ResolvedWindowRule& rule, const Destination& destination, const States& states
  ) {
    const wlr_box usable = m_view.opening().usableArea(destination.output);
    if (states.maximized) {
      const wlr_box box = m_view.floatingGeometry().maximizedBox(
          usable, states.maximizedToEdges, m_view.chrome().ruledTitleBarHeight(rule),
          destination.workspace != nullptr ? &destination.workspace->layoutConfig() : nullptr
      );
      m_view.floatingSize().request(box.width, box.height);
      m_view.maximize().setState(true);
    } else {
      m_floatingSize = m_view.floatingSize().ruleSize(rule, usable);
      m_view.floatingSize().request(m_floatingSize[0], m_floatingSize[1]);
    }
    // Keep the configured unit until the window first enters the scrolling layout.
    m_view.placement().setSavedScrollingExtent(
        {.px = rule.defaultScrollingExtentPx, .fraction = rule.defaultScrollingExtent}
    );
  }

  void OpeningConfigure::send(bool reconfigure) {
    m_floatingSize = {};
    if (!reconfigure) {
      m_view.chrome().configureXdgDecoration();
    }
    // Resolve window rules early to influence initial tiled/float decision and size.
    WindowRuleState state = m_view.rules().state();
    state.focused = false;
    state.floating = !m_view.opening().looksTiled();
    state.alone = false;
    // Only the initial XDG commit or the X11 map can claim a pad, never a fullscreen or maximize request.
    const ShellRole& role = m_view.role();
    if (!reconfigure || (role.xwayland() != nullptr && role.surface() != nullptr && role.surface()->mapped)) {
      m_view.openingRules().claimInheritedScratchpad(state);
    }
    ResolvedWindowRule rule = m_view.opening().resolveRules(state);
    if (m_view.opening().floating() && !rule.defaultFloating) {
      rule.defaultFloating = true;
    }
#if UMBRIEL_HAS_XWAYLAND
    if (m_view.role().passiveUtility()) {
      // The opening configure carries the frame's position, so start it where the client put the window.
      m_view.role().xwayland()->placeAtClientPosition();
    }
#endif
    const Destination destination = resolveDestination(rule);
    // The request policy sees the opening placement before the layout knows the window.
    state.floating = !destination.tiled;
    state.alone = applyAloneRules(rule, destination);
    const States states = resolveStates(rule, destination, state);

    // Before map the view can still resolve to another output. Tell the client the scale of the output it opens on
    // before its first configure: Wine converts its pixel size with that scale, and a correction after map leaves the
    // window larger than its content. A dialog that will attach opens on its parent's output instead
    // (output/opening_scale).
    const View* attachParent = m_view.attachment().wantsAttach() ? m_view.attachment().shellParent() : nullptr;
    if (DesktopOutput* output = attachParent != nullptr ? attachParent->currentOutput() : destination.output) {
      m_view.role().forEachSurface(&DesktopOutput::notifySurfaceScaleIter, output);
    }

    // With prefer_no_csd, floating windows are told they are tiled too, so client decorations drop the rounded
    // corners and shadows the border cannot follow.
    const bool tiledEdges = destination.tiled || config().appearance.preferNoCsd;
    m_view.role().setTiled(tiledEdges ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0);
    if (states.windowedFullscreen) {
      m_view.fullscreen().setWindowed(true);
    }
    if (states.fullscreen) {
      configureFullscreen(destination, reconfigure);
    } else if (destination.tiled) {
      configureTiled(rule, destination, states);
    } else {
      configureFloating(rule, destination, states);
    }
  }

} // namespace umbriel
