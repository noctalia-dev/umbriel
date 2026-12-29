#pragma once

#include <math.h>
#include <sys/param.h>

// Smooth corners span this multiple of their radius so their 45° point lands on the circle's:
// (1 - 1/sqrt(2)) / (1 - 2^(-1/4)).
#define FX_SMOOTH_CORNER_EXTENT 1.8409

// Whole pixels a corner of a width x height box can span along each edge. Circular corners span less.
static inline int fx_smooth_corner_extent(int radius, int width, int height) {
  const int half_min = (MIN(width, height) + 1) / 2;
  return MAX(radius, MIN((int)ceil(radius * FX_SMOOTH_CORNER_EXTENT), half_min));
}

#define FX_CORNER_SHAPE_STR_(x) #x
#define FX_CORNER_SHAPE_STR(x) FX_CORNER_SHAPE_STR_(x)
// Prepended to corner_shape.glsl wherever it is compiled.
#define FX_CORNER_SHAPE_GLSL_DEFINE                                                                                    \
  "#define UMBRIEL_SMOOTH_CORNER_EXTENT " FX_CORNER_SHAPE_STR(FX_SMOOTH_CORNER_EXTENT) "\n"
