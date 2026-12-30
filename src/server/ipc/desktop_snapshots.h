#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class EffectRegistry;
  class EffectSelections;
  class LayerSurface;
  class OutputTopology;
  class PointerHold;
  class ScratchpadManager;
  class View;
  class WorkspaceInventory;

  // What is on the desktop, as the listing commands reply and the events of the same name carry it.

  nlohmann::json windowsSnapshot(
      std::span<const std::unique_ptr<View>> views, const ScratchpadManager* scratchpads, const PointerHold& hold
  );
  // One window, byte-identical to its entry in the listing.
  nlohmann::json windowSnapshot(const View& view, const ScratchpadManager* scratchpads, const PointerHold& hold);
  // Workspaces waiting for an output follow the ones on an output.
  nlohmann::json workspacesSnapshot(const DesktopOutputs& outputs, const WorkspaceInventory& inventory);
  nlohmann::json layersSnapshot(std::span<const std::unique_ptr<LayerSurface>> surfaces);
  nlohmann::json
  outputsSnapshot(const OutputTopology& topology, const DesktopOutput* preferred, const WorkspaceInventory& inventory);
  // Every preset and pool, and what each window, output, and the cursor run.
  nlohmann::json
  effectsSnapshot(const EffectRegistry& registry, const EffectSelections& selections, const OutputTopology& topology);

} // namespace umbriel
