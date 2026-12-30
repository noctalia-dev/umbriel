#pragma once

#include "wlr.h"

namespace umbriel::shellMaterial {

  using Material = fx_shell_material;

  // Whether two materials draw the same body. The panel joined to it and the rasterized tiles may still differ.
  bool sameBody(const Material& a, const Material& b);

  // Applies the configured shadow. `m.shadow_alpha` is the client's multiplier on the way in, so resolve a copy: a
  // reload restyles idle surfaces from the committed value.
  void resolveShadow(Material& m);

  // How far a material draws past its body along the axis its shadow is offset by `offset` on.
  float padding(const Material& m, float offset);

} // namespace umbriel::shellMaterial
