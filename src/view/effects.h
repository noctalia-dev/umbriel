#pragma once

#include "config/effects.h"
#include "scene/effect_selection.h"

#include <span>
#include <string>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_node;

namespace umbriel {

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

  // Persistent effects of one view. Ledger instances are keyed by the scene node carrying the slot, so the live
  // window and its overview card track visibility and output separately.
  class ViewEffects {
  public:
    void syncNames(const Effects& effects, std::string_view backdrop);
    void resetSlots();
    EffectSlot& slot(EffectKind kind) { return kind == EffectKind::Border ? m_borderSlot : m_windowSlot; }
    const EffectSlot& slot(EffectKind kind) const { return kind == EffectKind::Border ? m_borderSlot : m_windowSlot; }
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
      // How much of the border effect survives while the border color leaves focus, 0..1, and whether this view fades
      // at all. A zero alpha clears the slots instead of drawing: the engine reads a zero fade as "no fade", so a
      // finished fade must never be bound. Overview cards and a configuration without border_fade do not fade.
      float borderFade = 1.0F;
      bool fadeFocus = false;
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
    EffectSlot m_borderSlot;
    EffectSlot m_windowSlot;
    std::string m_border;
    std::string m_window;
    std::string m_backdrop;
    bool m_overlay = false;            // the border preset names an overlay
    std::vector<const void*> m_owners; // nodes registered in the ledger
  };

} // namespace umbriel
