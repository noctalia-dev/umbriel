#include "view/effects.h"

#include "config/config.h"
#include "scene/effect_registry.h"

#include <algorithm>

extern "C" {
#include <umbrielfx/render/effect.h>
}

// clang-format off
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    struct WindowSlots {
      unsigned window;
      unsigned overlay;
    };

    WindowSlots windowSlots(const wlr_scene_node* node) {
      return node->type == WLR_SCENE_NODE_BLUR ? WindowSlots{FX_SLOT_MATERIAL_WINDOW, FX_SLOT_MATERIAL_OVERLAY}
                                               : WindowSlots{FX_SLOT_WINDOW, FX_SLOT_OVERLAY};
    }
  } // namespace

  void clearWindowEffectSlots(wlr_scene_node* node) {
    if (node != nullptr) {
      const auto slots = windowSlots(node);
      wlr_scene_node_set_animation(node, slots.window, nullptr, nullptr);
      wlr_scene_node_set_animation(node, slots.overlay, nullptr, nullptr);
    }
  }

  void ViewEffects::resetSlots() {
    m_borderSlot = {};
    m_windowSlot = {};
    m_border.clear();
    m_window.clear();
    m_backdrop.clear();
    m_overlay = false;
  }

  void ViewEffects::syncNames(const Effects& effects, std::string_view backdrop) {
    if (backdrop == kEffectOff) {
      backdrop = {};
    }
    // Keep owners until apply() has cleared the old slots, including when the
    // last window and backdrop selections disappear in the same reload.
    m_backdrop = backdrop;
    m_border = m_borderSlot.effectiveName();
    m_window = m_windowSlot.effectiveName();
    const EffectPreset* border = m_border.empty() ? nullptr : findEffectPreset(effects, m_border);
    m_overlay = border != nullptr && !border->overlay.empty();
  }

  int ViewEffects::borderPadding() const {
    if (m_border.empty()) {
      return 0;
    }
    const EffectRegistry& registry = effectRegistry();
    return borderPresetPadding(
        registry.presetConfig(m_border), registry.preset(m_border, EffectKind::Border) != nullptr
    );
  }

  void ViewEffects::track(const void* owner) {
    if (std::ranges::find(m_owners, owner) == m_owners.end()) {
      m_owners.push_back(owner);
    }
  }

  void ViewEffects::untrack(const void* owner) {
    if (owner == nullptr || std::erase(m_owners, owner) == 0) {
      return;
    }
    effectRegistry().removeInstance(owner);
  }

  void ViewEffects::apply(const ApplyInput& input) {
    EffectRegistry& registry = effectRegistry();
    const bool gateOpen = input.border != nullptr && !m_border.empty() && borderEffectApplies(input.gate);
    fx_effect_shader* shader = gateOpen ? registry.preset(m_border, EffectKind::Border) : nullptr;
    const EffectPreset* preset = shader != nullptr ? registry.presetConfig(m_border) : nullptr;
    const bool advancing = preset != nullptr && preset->animated && preset->speed > 0.0F;
    const float seconds = advancing ? input.seconds * preset->speed : 0.0F;
    if (preset == nullptr) {
      if (input.border != nullptr) {
        wlr_scene_node_set_animation(input.border, FX_SLOT_BORDER_EFFECT, nullptr, nullptr);
      }
      untrack(input.border);
    } else {
      fx_animation_parameters parameters{};
      parameters.scale = input.scale;
      registry.fillTimeUniforms(parameters, seconds, *preset, shader);
      if (preset->light) {
        parameters.light = {
            .enabled = true,
            .spread = static_cast<float>(preset->light->spread) * input.scale,
            .intensity = preset->light->intensity,
            .threshold = preset->light->threshold,
        };
      }
      wlr_scene_node_set_animation(input.border, FX_SLOT_BORDER_EFFECT, shader, &parameters);
      track(input.border);
      registry.updateInstance(
          input.border,
          {
              .output = input.output,
              .visible = wlr_scene_node_visible_in_box(input.border, &input.outputBox),
              .readsTime = fx_effect_shader_reads(shader, "umbriel_time"),
              .advancing = advancing && input.clockAdvancing,
          }
      );
    }
    fx_effect_shader* backdrop = m_backdrop.empty() ? nullptr : registry.preset(m_backdrop, EffectKind::Backdrop);
    if (backdrop != nullptr || !m_owners.empty()) {
      for (wlr_scene_node* node : input.backdrops) {
        if (node == nullptr) {
          continue;
        }
        if (backdrop != nullptr && node->enabled) {
          fx_animation_parameters parameters{};
          parameters.scale = input.scale;
          registry.fillBackdropUniforms(parameters, input.seconds, *registry.presetConfig(m_backdrop), backdrop);
          wlr_scene_node_set_animation(node, FX_SLOT_WINDOW, backdrop, &parameters);
          track(node);
          registry.updateInstance(
              node,
              {
                  .output = input.output,
                  .visible = wlr_scene_node_visible_in_box(node, &input.outputBox),
                  .readsTime = fx_effect_shader_reads(backdrop, "umbriel_time"),
                  .advancing = input.clockAdvancing,
              }
          );
        } else {
          wlr_scene_node_set_animation(node, FX_SLOT_WINDOW, nullptr, nullptr);
          untrack(node);
        }
      }
    }
    applyWindowSlots(input, preset, seconds, advancing, backdrop != nullptr);
  }

  void ViewEffects::applyWindowSlots(
      const ApplyInput& input, const EffectPreset* border, float borderSeconds, bool borderAdvancing, bool hasBackdrop
  ) {
    if (input.surface == nullptr) {
      return;
    }
    EffectRegistry& registry = effectRegistry();
    // Window slot: the default or window_effect preset, regardless of focus. Overlay: the border preset's window
    // preset, only while the border effect applies.
    const EffectPreset* windowPreset = m_window.empty() ? nullptr : registry.presetConfig(m_window);
    fx_effect_shader* windowShader = windowPreset != nullptr ? registry.preset(m_window, EffectKind::Window) : nullptr;
    const EffectPreset* overlayPreset =
        border != nullptr && !border->overlay.empty() ? registry.presetConfig(border->overlay) : nullptr;
    fx_effect_shader* overlayShader =
        overlayPreset != nullptr ? registry.preset(border->overlay, EffectKind::Window) : nullptr;
    const auto bindSlot = [&](wlr_scene_node* node, unsigned slot, const EffectPreset* preset, fx_effect_shader* shader,
                              float seconds) {
      if (shader == nullptr) {
        wlr_scene_node_set_animation(node, slot, nullptr, nullptr);
        return;
      }
      fx_animation_parameters parameters{};
      parameters.scale = input.scale;
      registry.fillTimeUniforms(parameters, seconds, *preset, shader);
      wlr_scene_node_set_animation(node, slot, shader, &parameters);
    };
    const auto bind = [&](wlr_scene_node* node, bool enabled) {
      if (!enabled) {
        clearWindowEffectSlots(node);
        return;
      }
      const auto slots = windowSlots(node);
      bindSlot(node, slots.window, windowPreset, windowShader, input.seconds);
      bindSlot(node, slots.overlay, overlayPreset, overlayShader, borderSeconds);
    };
    // Share the material rectangle only when the backdrop's clip and opacity
    // also suit the independent window slots. Otherwise shade its completed
    // contribution on the surface, retaining the window's coverage and alpha.
    const auto materialTarget = [&](wlr_scene_node* node) {
      if (node == nullptr || !node->enabled || wlr_scene_node_get_clip_region(node) != nullptr) {
        return false;
      }
      if (hasBackdrop) {
        return true;
      }
      const auto& blur = config().appearance.blur;
      const auto* target = wlr_scene_blur_from_node(node);
      // Native blur's alpha includes its focus-rule fade. Applying that fade
      // after the material would also fade a still-selected window/overlay.
      return blur.enabled && blur.radius > 0 && blur.passes > 0 && target->strength > 0 && target->alpha == 1.0F;
    };
    auto* client = input.backdrops.empty() ? nullptr : input.backdrops.front();
    const bool active = windowShader != nullptr || overlayShader != nullptr;
    const bool shared = active && materialTarget(client);
    bind(input.surface, !shared);
    if (client != nullptr) {
      bind(client, shared);
    }
    // Only the title bar follows the client. Further entries belong to popups.
    if (input.backdrops.size() > 1 && input.backdrops[1] != nullptr) {
      auto* titlebar = input.backdrops[1];
      bind(titlebar, shared && materialTarget(titlebar));
    }
    if (input.captureSurface != nullptr) {
      bind(input.captureSurface, config().effects.inCapture);
    }
    // Two instances on the surface node, keyed by the node and by its addons member so each has its own owner: the
    // window slot follows the output's clock, the overlay advances only while the border's clock does.
    const bool visible = active && wlr_scene_node_visible_in_box(input.surface, &input.outputBox);
    const auto instance = [&](const void* owner, const fx_effect_shader* program, bool advancing) {
      if (program == nullptr) {
        untrack(owner);
        return;
      }
      track(owner);
      registry.updateInstance(
          owner,
          {
              .output = input.output,
              .visible = visible,
              .readsTime = fx_effect_shader_reads(program, "umbriel_time"),
              .advancing = advancing && input.clockAdvancing,
          }
      );
    };
    instance(input.surface, windowShader, true);
    instance(&input.surface->addons, overlayShader, borderAdvancing);
  }

  void ViewEffects::detach() {
    EffectRegistry& registry = effectRegistry();
    for (const void* owner : m_owners) {
      registry.removeInstance(owner);
    }
    m_owners.clear();
  }

  void ViewEffects::detachNodes(
      wlr_scene_node* surface, wlr_scene_node* border, wlr_scene_node* backdrop, wlr_scene_node* titlebar
  ) {
    untrack(titlebar);
    untrack(backdrop);
    untrack(surface);
    if (surface != nullptr) {
      untrack(&surface->addons);
    }
    untrack(border);
  }

} // namespace umbriel
