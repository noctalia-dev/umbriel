#pragma once

#include <span>

namespace umbriel::shellMaterial {
  struct Canvas;
  struct Entry;
  class Protocol;

  // Joins `lower`, a bar or a panel, with its counterpart among the entries above it. `lower` then draws both as one
  // material and the other entry is absorbed. Nothing changes when geometry, stacking or capture policy forbids it.
  void joinPanel(const Protocol& protocol, const Canvas& canvas, Entry& lower, std::span<Entry> above);

} // namespace umbriel::shellMaterial
