#pragma once

#include "config/effects.h"
#include "scene/effect_selection.h"

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_node;

namespace umbriel {

  inline constexpr std::array kViewEffectKinds = {EffectKind::Border, EffectKind::Window, EffectKind::Backdrop};

  constexpr bool isViewEffect(EffectKind kind) { return std::ranges::contains(kViewEffectKinds, kind); }

  struct BorderEffectGate {
    bool focused = false;
    bool allowUnfocused = false;
    bool decorated = false;
    bool urgent = false;
    bool fullscreen = false;
  };
  bool borderEffectApplies(const BorderEffectGate& gate);
  // A border preset's padding, 0 unless its program compiled.
  int borderPresetPadding(const EffectPreset* preset, bool compiled);
  // Removes the window and overlay slots from `node`; null is a no-op.
  void clearWindowEffectSlots(wlr_scene_node* node);

  class EffectRegistry;

  // Persistent effects of one view. Ledger instances are keyed by the scene node carrying the slot, so the live
  // window and its overview card track visibility and output separately.
  class ViewEffects {
  public:
    explicit ViewEffects(EffectRegistry& registry) : m_registry(registry) {}
    void syncNames(const Effects& effects);
    void resetSlots();
    auto& slot(this auto& self, EffectKind kind) {
      switch (kind) {
      case EffectKind::Border:
        return self.m_borderSlot;
      case EffectKind::Window:
        return self.m_windowSlot;
      case EffectKind::Backdrop:
        return self.m_backdropSlot;
      default:
        std::unreachable();
      }
    }
    const std::string& borderName() const { return m_border; }
    const std::string& windowName() const { return m_window; }
    const std::string& backdropName() const { return m_backdrop; }
    // Preset padding, 0 when no border preset with a compiled program is selected.
    int borderPadding() const;
    struct ApplyInput {
      wlr_scene_node* surface = nullptr;
      wlr_scene_node* border = nullptr;
      std::span<wlr_scene_node* const> backdrops;
      wlr_scene_node* captureSurface = nullptr; // the isolated capture scene's surface tree node
      BorderEffectGate gate;
      float scale = 1.0F;
      float seconds = 0.0F; // the output's effect time; only read when an effect is configured
      bool clockAdvancing = true;
      const void* output = nullptr; // the output driving this instance's frames
      wlr_box outputBox{};          // that output's layout box: an instance is visible only inside it
    };
    // True when a border, window, or backdrop preset is selected for this view: the caller reads the clock only then.
    bool configured() const { return !m_border.empty() || !m_window.empty() || !m_backdrop.empty(); }
    // True when apply() reads `surface`: a window preset or a border preset with an overlay is selected, or a node of
    // this view is in the ledger.
    bool needsSurface() const { return !m_window.empty() || m_overlay || !m_owners.empty(); }
    void apply(const ApplyInput& input);
    // Ledger removal for every node this object registered; slots are cleared by the caller.
    void detach();
    // Ledger removal for one set of nodes (an overview card being destroyed).
    void detachNodes(
        wlr_scene_node* surface, wlr_scene_node* border, wlr_scene_node* backdrop, wlr_scene_node* titlebar = nullptr
    );

  private:
    void track(const void* owner);   // remember a ledger owner so detach() can drop it
    void untrack(const void* owner); // remove from the ledger and forget it; null is a no-op
    void
    applyWindowSlots(const ApplyInput& input, const EffectPreset* border, float borderSeconds, bool borderAdvancing);
    EffectRegistry& m_registry;
    EffectSlot m_borderSlot;
    EffectSlot m_windowSlot;
    EffectSlot m_backdropSlot;
    std::string m_border;
    std::string m_window;
    std::string m_backdrop;
    bool m_overlay = false;            // the border preset names an overlay
    std::vector<const void*> m_owners; // nodes registered in the ledger
  };

} // namespace umbriel
