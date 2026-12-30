#pragma once

struct wl_display;
struct wlr_seat;

namespace umbriel {
  // Makes a PNG the clipboard selection. Takes ownership of the descriptor.
  void setClipboardImage(wlr_seat* seat, wl_display* display, int png);
} // namespace umbriel
