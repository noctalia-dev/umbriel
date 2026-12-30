#pragma once

#include <span>

namespace umbriel::shellMaterial {
  struct Canvas;
  struct Entry;
  class Protocol;

  // Draws the backing of every entry, which are ordered bottom first. Panels join their bars, and touching bodies of
  // one client share an outline. Throws std::bad_alloc.
  void drawEntries(const Protocol& protocol, const Canvas& canvas, std::span<Entry> entries);

} // namespace umbriel::shellMaterial
