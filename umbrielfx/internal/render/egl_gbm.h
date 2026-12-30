#ifndef RENDER_EGL_GBM_H
#define RENDER_EGL_GBM_H

#include "render/egl.h"

#include <stdbool.h>

// Shared with egl.c, which keeps wlroots' names for them.
struct wlr_egl* egl_create(void);
bool egl_init(struct wlr_egl* egl, EGLenum platform, void* remote_display, bool allow_software);
int open_render_node(int drm_fd);

// Initializes `egl` on a GBM device it creates for the node of `drm_fd` and owns until wlr_egl_destroy. On failure
// `egl` holds no device.
bool egl_gbm_init(struct wlr_egl* egl, int drm_fd, bool allow_software);
// Duplicates the descriptor of the GBM device `egl` owns, or returns -1.
int egl_gbm_dup_drm_fd(struct wlr_egl* egl);

#endif
