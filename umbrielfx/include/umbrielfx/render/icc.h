#ifndef UMBRIELFX_RENDER_ICC_H
#define UMBRIELFX_RENDER_ICC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct wlr_color_transform;

// Decode an RGB display profile into the renderer's linear sRGB working space.
struct wlr_color_transform* fx_color_transform_init_icc_to_linear(const void* data, size_t size);

#ifdef __cplusplus
}
#endif

#endif
