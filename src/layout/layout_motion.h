#pragma once

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  // One member of a layout transition: the box it leaves and the box it arrives at. Every member of a transition is
  // interpolated with the same progress, so two members separated along an axis in both `from` and `to` never cross.
  struct MotionBox {
    wlr_box from{};
    wlr_box to{};
  };

  // Interpolate edges independently, retaining fractions until the renderer rounds physical pixels. Shared edges
  // stay together. width = right - left (may be 0).
  wlr_fbox interpolateBox(const wlr_box& from, const wlr_box& to, double progress);

  // Position and size on separate timelines: the origin follows `positionProgress` and the size `sizeProgress`. With
  // equal progresses this is interpolateBox(from, to, progress). Unequal ones can make neighbours overlap mid-way.
  wlr_fbox interpolateBox(const wlr_box& from, const wlr_box& to, double positionProgress, double sizeProgress);

  // An output's logical box and the physical pixels it covers.
  struct OutputGrid {
    wlr_box box{};
    double scale = 1.0;
    int pixelWidth = 0;
    int pixelHeight = 0;
  };

  // The axes a motion may treat as a move without a resize.
  struct PureMove {
    bool x = true;
    bool y = true;
  };

  // Align resizing motion endpoints on the output's pixel grid. Pure-move axes (unchanged size across the motion)
  // interpolate logical origins and keep their logical size so touching tiles share an exact displacement without
  // stretching buffers. When a motion mixes resizes and moves on an axis, clear that axis in `allowed` so both sides
  // of a shared edge use aligned endpoints. Retargets retain the last fractional presentation.
  wlr_fbox interpolatePresentationBox(
      const MotionBox& motion, double positionProgress, double sizeProgress, const OutputGrid& grid,
      const wlr_fbox* presentedFrom = nullptr, PureMove allowed = {}
  );

  // True when some axis and order separates `a` and `b` on both sides of the transition, i.e. interpolating them with
  // a shared progress can never make them cross. False marks a pair whose side relation changes (a rearrangement).
  bool keepsSeparation(const MotionBox& a, const MotionBox& b);

} // namespace umbriel
