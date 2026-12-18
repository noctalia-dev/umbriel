#pragma once

// Smooth corners span this multiple of their radius so their 45° point lands on the circle's:
// (1 - 1/sqrt(2)) / (1 - 2^(-1/4)).
#define FX_SMOOTH_CORNER_EXTENT 1.8409

#define FX_CORNER_SHAPE_STR_(x) #x
#define FX_CORNER_SHAPE_STR(x) FX_CORNER_SHAPE_STR_(x)
// Prepended to corner_shape.glsl wherever it is compiled.
#define FX_CORNER_SHAPE_GLSL_DEFINE                                                                                    \
  "#define UMBRIEL_SMOOTH_CORNER_EXTENT " FX_CORNER_SHAPE_STR(FX_SMOOTH_CORNER_EXTENT) "\n"
