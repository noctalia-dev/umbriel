#pragma once

struct wlr_box;

namespace umbriel {

  class View;

  // Carries a floating scratchpad window from one usable area to another, keeping its place in proportion, and its size
  // too with `proportionalSize`. `reposition` is clear for a window that is already where it belongs.
  void remapScratchpadWindow(
      View& view, const wlr_box& from, const wlr_box& to, bool proportionalSize, bool reposition = true
  );

} // namespace umbriel
