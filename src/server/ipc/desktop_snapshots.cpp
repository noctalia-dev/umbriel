#include "server/ipc/desktop_snapshots.h"

#include "config/config.h"
#include "core/client_pid.h"
#include "core/output_identity.h"
#include "input/pointer_grab.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/output_topology.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/effect_selection.h"
#include "scene/output_effects.h"
#include "view/effect_selections.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    const char* layerName(uint32_t layer) {
      switch (layer) {
      case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
        return "background";
      case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
        return "bottom";
      case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
        return "top";
      case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
        return "overlay";
      default:
        return "unknown";
      }
    }

    const char* keyboardInteractivityName(uint32_t interactivity) {
      switch (interactivity) {
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE:
        return "none";
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE:
        return "exclusive";
      case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND:
        return "on_demand";
      default:
        return "unknown";
      }
    }

    constexpr std::pair<uint32_t, const char*> kLayerAnchors[] = {
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP, "top"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, "bottom"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, "left"},
        {ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT, "right"},
    };

    nlohmann::json effectSlotJson(const EffectSlot& slot, bool border = false) {
      nlohmann::json result{
          {"name", slot.name},
          {"pool", slot.pool},
          {"source", effectSelectorSourceName(slot.source())},
          {"suppressed", slot.suppressed},
      };
      if (border) {
        const EffectPreset* preset = findEffectPreset(config().effects, slot.name);
        result["overlay"] = preset != nullptr ? preset->overlay : "";
      }
      return result;
    }

    const char* transformName(wl_output_transform transform) {
      switch (transform) {
      case WL_OUTPUT_TRANSFORM_NORMAL:
        return "normal";
      case WL_OUTPUT_TRANSFORM_90:
        return "90";
      case WL_OUTPUT_TRANSFORM_180:
        return "180";
      case WL_OUTPUT_TRANSFORM_270:
        return "270";
      case WL_OUTPUT_TRANSFORM_FLIPPED:
        return "flipped";
      case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        return "flipped-90";
      case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        return "flipped-180";
      case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        return "flipped-270";
      }
      return "unknown";
    }

    // What a workspace reports wherever it is; its place among the outputs is the caller's.
    nlohmann::json workspaceEntry(const Workspace& workspace) {
      const auto& views = workspace.allViews();
      const View* focusedView = workspace.focusedView();
      const char* focusedId =
          focusedView != nullptr && focusedView->mapped() ? focusedView->foreign().identifier() : nullptr;
      return {
          {"id", workspace.id()},
          {"name", workspace.name()},
          {"named", workspace.named()},
          {"persistent", workspace.persistent()},
          {"home_output",
           workspace.homeOutput().empty() ? nlohmann::json(nullptr) : nlohmann::json(workspace.homeOutput())},
          {"occupied", workspace.occupancy().occupied()},
          {"window_count",
           std::ranges::count_if(
               views, [](const View* view) { return view->mapped() && !view->placement().pinned(); }
           )},
          {"focused_window", focusedId != nullptr ? focusedId : ""},
          {"urgent", std::ranges::any_of(views, [](const View* view) { return view->activation().urgent(); })},
          {"layout", std::string(layoutModeName(workspace.layoutMode()))},
          {"layout_override", workspace.layoutModeOverride().has_value()},
      };
    }

    using PendingLayouts = std::map<const Workspace*, std::unique_ptr<Layout>>;

    // One `windows` listing entry for `view`. `focused-window` shares this builder so its reply is
    // byte-identical to the entry the listing prints for the same window.
    nlohmann::json windowEntry(
        const View& view, const ScratchpadManager* scratchpads, const PointerHold& hold, PendingLayouts& pendingLayouts
    ) {
      nlohmann::json entry;
      entry["id"] = view.foreign().identifier() != nullptr ? view.foreign().identifier() : "";
      // A scratchpad's workspace is no workspace clients can name.
      const Workspace* listed =
          view.workspace() != nullptr && !view.workspace()->scratchpad() ? view.workspace() : nullptr;
      entry["workspace"] = listed != nullptr ? listed->id() : "";
      entry["scratchpad"] = scratchpads != nullptr ? std::string(scratchpads->nameFor(&view)) : std::string{};
      entry["active"] = view.activation().activated();
      entry["app_id"] = view.role().appId() != nullptr ? view.role().appId() : "";
      entry["title"] = view.role().title() != nullptr ? view.role().title() : "";
      entry["initial_title"] = view.rules().initialTitle().value_or("");
      entry["xdg_tag"] = view.xdgTag().value_or("");
      entry["sandbox_engine"] = view.role().sandboxEngine().value_or("");
      entry["content_type"] = contentTypeName(view.content().type());
      entry["floating"] = view.placement().floating();
      entry["title_bar"] = view.chrome().titleBarHeight() > 0;
      entry["fullscreen"] = view.role().scheduledFullscreen();
      entry["windowed_fullscreen"] = view.role().windowedFullscreen();
      entry["maximized"] = view.role().scheduledMaximized();
      entry["maximized_to_edges"] = view.maximize().toEdges();
      entry["pinned"] = view.placement().pinned();
      // Attachments share their parent's visibility, including minimized and hidden tabs.
      const View* root = view.attachment().root();
      entry["visible"] = root->placement().pinned()
          || (root->onActiveWorkspace()
              && !root->tabHidden()
              && !root->layoutCovered()
              && !root->minimize().minimized());
      const DesktopOutput* output = view.currentOutput();
      entry["output"] = output != nullptr ? output->wlr()->name : "";
      const View* parent = view.attachment().shellParent();
      entry["parent"] =
          parent != nullptr && parent->foreign().identifier() != nullptr ? parent->foreign().identifier() : "";
      // Membership of a tab group, the tab's place among its tabs, and whether the group shows another tab.
      int tabIndex = -1;
      int column = -1;
      int row = -1;
      if (const Workspace* home = view.workspace()) {
        const Layout& layout = home->layout();
        const int layoutColumn = layout.columnOf(&view);
        const TabGroup* group =
            layoutColumn >= 0 ? tabGroupOf(layout.columns()[static_cast<size_t>(layoutColumn)], &view) : nullptr;
        if (group != nullptr) {
          tabIndex = layout.rowOf(&view) - static_cast<int>(group->first);
        }
        // Only the scrolling strip has an order of columns and rows that holds still for clients.
        if (layoutColumn >= 0 && home->scrollingLayout() != nullptr) {
          column = layoutColumn;
          row = layout.rowOf(&view);
        }
      }
      entry["column"] = column;
      entry["row"] = row;
      entry["tabbed"] = tabIndex >= 0;
      entry["tab_index"] = tabIndex;
      entry["tab_hidden"] = view.tabHidden();
      entry["minimizable"] = view.minimize().eligible();
      entry["minimized"] = view.minimize().minimized();
      entry["region"] = view.region().current() ? nlohmann::json(windowRegionName(*view.region().current()))
                                                : nlohmann::json(nullptr);
      entry["border_effect"] = effectSlotJson(view.effectBindings().slot(EffectKind::Border), true);
      entry["window_effect"] = effectSlotJson(view.effectBindings().slot(EffectKind::Window));
      entry["backdrop_effect"] = effectSlotJson(view.effectBindings().slot(EffectKind::Backdrop));
      // Workspace-local remembered focus. Seat-global activation is reported
      // separately by `active`; scratchpad windows have no workspace focus.
      entry["focused"] = listed != nullptr && listed->focusedView() == &view;
      entry["urgent"] = view.activation().urgent();
      entry["xwayland"] = view.role().xwayland() != nullptr;
      // -1 whenever the owning process is unknown: an X11 client that publishes no _NET_WM_PID.
      entry["pid"] = view.role().pid();
      // Tiled windows report their layout slot, which the layout computes even for hidden workspaces; floats report
      // their own position. Ordering a listing by these positions then matches the strip (scrolling) or tile tree
      // (dwindle) regardless of visibility or in-flight animations. A fullscreen tile reports the output box it covers
      // instead.
      if (Workspace* workspace = view.workspace(); workspace != nullptr && workspace->layout().columnOf(&view) >= 0) {
        // Preview stale targets without applying client configures, rules, or bindings.
        const Layout* layout = &workspace->layout();
        if (workspace->arrangePending()) {
          auto [entry, inserted] = pendingLayouts.try_emplace(workspace);
          if (inserted) {
            entry->second = workspace->previewArrangedLayout();
          }
          if (entry->second != nullptr) {
            layout = entry->second.get();
          }
        }
        const wlr_box box = workspace->projection().scrolledBox(&view, layout);
        entry["x"] = box.x;
        entry["y"] = box.y;
      } else if ((view.placement().floating() && hold.moves(&view)) || hold.toplevelDrag() == &view) {
        // Floating and data-device toplevel drags move the scene node before
        // committing the saved target.
        entry["x"] = view.motion().layoutX();
        entry["y"] = view.motion().layoutY();
      } else {
        entry["x"] = view.motion().targetX();
        entry["y"] = view.motion().targetY();
      }
      // The size the window covers, which is its committed window geometry unless the client left that box behind a
      // configure it already redrew for. Reporting the stale box would disagree with what is on screen.
      const wlr_box content = view.presentation().contentBox();
      entry["w"] = content.width;
      entry["h"] = content.height;
      return entry;
    }

  } // namespace

  nlohmann::json windowsSnapshot(
      std::span<const std::unique_ptr<View>> views, const ScratchpadManager* scratchpads, const PointerHold& hold
  ) {
    nlohmann::json windows = nlohmann::json::array();
    PendingLayouts pendingLayouts;
    for (const auto& view : views) {
      if (view->mapped()) {
        windows.push_back(windowEntry(*view, scratchpads, hold, pendingLayouts));
      }
    }
    return windows;
  }

  nlohmann::json windowSnapshot(const View& view, const ScratchpadManager* scratchpads, const PointerHold& hold) {
    PendingLayouts pendingLayouts;
    return windowEntry(view, scratchpads, hold, pendingLayouts);
  }

  nlohmann::json workspacesSnapshot(const DesktopOutputs& outputs, const WorkspaceInventory& inventory) {
    nlohmann::json workspaces = nlohmann::json::array();
    const DesktopOutput* preferred = outputs.preferred();
    for (const DesktopOutput* output : outputs.all()) {
      const WorkspaceGroup* group = inventory.groupOn(output);
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        const Workspace* workspace = group->workspaceAt(index);
        if (workspace == nullptr) {
          continue;
        }
        nlohmann::json entry = workspaceEntry(*workspace);
        entry["index"] = workspace->index() + 1;
        entry["output"] = output->wlr()->name;
        entry["active"] = workspace->active();
        entry["previous"] = workspace == group->previous();
        entry["focused"] = output == preferred && workspace->active();
        workspaces.push_back(std::move(entry));
      }
    }
    for (const auto& workspace : inventory.parked()) {
      nlohmann::json entry = workspaceEntry(*workspace);
      entry["index"] = nullptr;
      entry["output"] = nullptr;
      entry["active"] = false;
      entry["previous"] = false;
      entry["focused"] = false;
      workspaces.push_back(std::move(entry));
    }
    return workspaces;
  }

  nlohmann::json layersSnapshot(std::span<const std::unique_ptr<LayerSurface>> surfaces) {
    nlohmann::json layers = nlohmann::json::array();
    for (const auto& l : surfaces) {
      auto* s = l->layerSurface();
      if (s == nullptr) {
        continue;
      }
      nlohmann::json entry;
      const wlr_layer_surface_v1_state& state = s->current;
      entry["layer"] = layerName(state.layer);
      entry["namespace"] = s->namespace_ != nullptr ? s->namespace_ : "";
      entry["output"] = s->output != nullptr ? s->output->name : "";
      entry["mapped"] = l->mapped();
      entry["pid"] = surfaceClientPid(s->surface);
      entry["keyboard_interactivity"] = keyboardInteractivityName(state.keyboard_interactive);
      entry["focused"] = l->hasKeyboardFocus();
      entry["exclusive_zone"] = state.exclusive_zone;
      nlohmann::json anchor = nlohmann::json::array();
      for (const auto& [edge, name] : kLayerAnchors) {
        if ((state.anchor & edge) != 0) {
          anchor.push_back(name);
        }
      }
      entry["anchor"] = std::move(anchor);
      entry["margin"] = {
          {"top", state.margin.top},
          {"right", state.margin.right},
          {"bottom", state.margin.bottom},
          {"left", state.margin.left},
      };
      // Layout coordinates of the arranged surface; zero until its first arrange.
      int x = 0;
      int y = 0;
      if (l->scene() != nullptr) {
        wlr_scene_node_coords(&l->scene()->tree->node, &x, &y);
      }
      entry["x"] = x;
      entry["y"] = y;
      entry["w"] = state.actual_width;
      entry["h"] = state.actual_height;
      layers.push_back(std::move(entry));
    }
    return layers;
  }

  nlohmann::json
  outputsSnapshot(const OutputTopology& topology, const DesktopOutput* preferred, const WorkspaceInventory& inventory) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : topology.all()) {
      wlr_output* wlrOutput = output->wlr();
      nlohmann::json modes = nlohmann::json::array();
      wlr_output_mode* mode = nullptr;
      wl_list_for_each(mode, &wlrOutput->modes, link) {
        modes.push_back({
            {"width", mode->width},
            {"height", mode->height},
            {"refresh_mhz", mode->refresh},
            {"preferred", mode->preferred},
            {"current", mode == wlrOutput->current_mode},
        });
      }
      // A custom mode (virtual outputs, `output-create` sizes) is listed as the current one.
      if (wlrOutput->current_mode == nullptr && wlrOutput->width > 0 && wlrOutput->height > 0) {
        modes.push_back({
            {"width", wlrOutput->width},
            {"height", wlrOutput->height},
            {"refresh_mhz", wlrOutput->refresh},
            {"preferred", false},
            {"current", true},
        });
      }
      // Unknown when the output can neither change nor report variable refresh.
      nlohmann::json adaptiveSync = nullptr;
      const bool adaptiveSyncEnabled = wlrOutput->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      if (wlrOutput->adaptive_sync_supported || adaptiveSyncEnabled) {
        adaptiveSync = adaptiveSyncEnabled;
      }
      const OutputIdentity identity = output->identity();
      const bool hasIdentity = !identity.make.empty() || !identity.model.empty() || !identity.serial.empty();
      const bool desktopEnabled = output->desktopEnabled();
      const wlr_box layoutBox = output->layoutBox();
      const wlr_box usable = desktopEnabled ? output->usableArea() : wlr_box{};
      const WorkspaceGroup* group = inventory.groupOn(output.get());
      const Workspace* activeWorkspace = group != nullptr ? group->active() : nullptr;
      // Unknown while the output is off: nothing is drawn to scan out.
      nlohmann::json directScanout = nullptr;
      if (desktopEnabled && !output->dpmsOff()) {
        const DirectScanoutTracker& tracker = output->scanout().tracker();
        const DirectScanoutState& scanout = tracker.current();
        nlohmann::json window = nullptr;
        if (scanout.active && !scanout.windowId.empty()) {
          window = {{"id", scanout.windowId}, {"app_id", scanout.appId}, {"title", scanout.title}};
        }
        directScanout = {
            {"active", scanout.active},
            {"reason", scanout.active ? nlohmann::json(nullptr) : nlohmann::json(scanout.reason)},
            {"window", std::move(window)},
            {"commits", tracker.commits()},
            {"scanout_commits", tracker.scanoutCommits()},
            {"commit_seq", tracker.commitSeq()},
        };
      }
      outputs.push_back({
          {"name", wlrOutput->name},
          {"description", wlrOutput->description != nullptr ? wlrOutput->description : ""},
          {"make", identity.make},
          {"model", identity.model},
          {"serial", identity.serial},
          {"config_name", hasIdentity ? nlohmann::json(outputDescriptor(identity)) : nlohmann::json(nullptr)},
          {"physical_size", {{"width_mm", wlrOutput->phys_width}, {"height_mm", wlrOutput->phys_height}}},
          {"enabled", desktopEnabled},
          {"powered", desktopEnabled && !output->dpmsOff()},
          {"focused", output.get() == preferred},
          {"active_workspace", activeWorkspace != nullptr ? activeWorkspace->id() : ""},
          {"position", {{"x", layoutBox.x}, {"y", layoutBox.y}}},
          {"logical_size",
           {{"width", desktopEnabled ? layoutBox.width : 0}, {"height", desktopEnabled ? layoutBox.height : 0}}},
          {"usable_area", {{"x", usable.x}, {"y", usable.y}, {"width", usable.width}, {"height", usable.height}}},
          {"transform", transformName(wlrOutput->transform)},
          {"scale", wlrOutput->scale},
          {"adaptive_sync", std::move(adaptiveSync)},
          {"hdr_active", output->color().hdrActive()},
          {"direct_scanout", std::move(directScanout)},
          {"modes", std::move(modes)},
      });
    }
    return outputs;
  }

  nlohmann::json
  effectsSnapshot(const EffectRegistry& registry, const EffectSelections& selections, const OutputTopology& topology) {
    nlohmann::json presets = nlohmann::json::array();
    for (const auto& preset : config().effects.presets) {
      nlohmann::json entry{
          {"name", preset.name},
          {"kind", effectKindName(preset.kind)},
          {"state", registry.programState(preset.name)},
      };
      if (preset.kind == EffectKind::Border) {
        entry["overlay"] = preset.overlay;
      }
      presets.push_back(std::move(entry));
    }
    nlohmann::json pools = nlohmann::json::array();
    for (const auto& pool : config().effects.pools) {
      const auto counts = selections.holdCounts(pool);
      nlohmann::json members = nlohmann::json::array();
      for (size_t index = 0; index < pool.members.size(); ++index) {
        members.push_back({{"name", pool.members[index]}, {"held", counts[index]}});
      }
      pools.push_back(
          {{"name", pool.name},
           {"kind", effectKindName(pool.kind)},
           {"policy", effectSelectionPolicyName(pool.selection)},
           {"members", std::move(members)}}
      );
    }
    nlohmann::json owners = nlohmann::json::array();
    for (const View* view : selections.sortedViews()) {
      const char* id = view->foreign().identifier();
      owners.push_back({
          {"type", "window"},
          {"id", id != nullptr ? id : ""},
          {"app_id", view->role().appId() != nullptr ? view->role().appId() : ""},
          {"slots",
           {{"border", effectSlotJson(view->effectBindings().slot(EffectKind::Border), true)},
            {"backdrop", effectSlotJson(view->effectBindings().slot(EffectKind::Backdrop))},
            {"window", effectSlotJson(view->effectBindings().slot(EffectKind::Window))}}},
      });
    }
    std::vector<const Output*> outputs;
    for (const auto& output : topology.all()) {
      outputs.push_back(output.get());
    }
    std::ranges::sort(outputs, {}, [](const Output* output) { return std::string_view(output->wlr()->name); });
    for (const Output* output : outputs) {
      owners.push_back(
          {{"type", "output"},
           {"name", output->wlr()->name},
           {"slots", {{"screen", effectSlotJson(output->effects().screenSlot())}}}}
      );
    }
    return {
        {"presets", std::move(presets)},
        {"pools", std::move(pools)},
        {"cursor", effectSlotJson(selections.cursorSlot())},
        {"owners", std::move(owners)},
    };
  }

} // namespace umbriel
