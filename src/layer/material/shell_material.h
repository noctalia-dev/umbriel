#pragma once

#include "core/dirty.h"
#include "layer/material/protocol.h"

#include <span>

struct wl_display;
struct wlr_box;
struct wlr_scene_output;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  // The backings the compositor draws for shell surfaces (umbriel_shell_material_v1). The layer trees of an output are
  // indexed by zwlr_layer_shell_v1.layer.
  class ShellMaterial {
  public:
    // Throws std::runtime_error when the protocol cannot be served.
    explicit ShellMaterial(wl_display* display) : m_protocol(display) {}

    // Whether this layer surface is drawn over a backing of its own.
    bool active(wlr_surface* surface) const;
    // Whether the client asked for blur behind the visible pixels of this surface.
    bool alphaBlur(wlr_surface* surface) const;

    // Follows a commit of a layer surface. Returns what its output has to redo.
    Dirty committed(wlr_surface* surface);
    // `tree` is rooted at the popup's window geometry, not at the wl_surface origin. Without one the shadow is hidden.
    void updatePopup(wlr_surface* surface, wlr_scene_tree* tree, const wlr_box& geometry);

    // Takes the output's decorative frame out of `usable`. `area` is the output at its logical size.
    void reserve(std::span<wlr_scene_tree* const> layers, const wlr_box& area, wlr_box& usable) const;
    // Brings every backing on the output in line with the surfaces as they are placed and stacked now.
    void update(wlr_scene_output* output, std::span<wlr_scene_tree* const> layers);

  private:
    shellMaterial::Protocol m_protocol;
  };

} // namespace umbriel
