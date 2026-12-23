#ifndef UMBRIELFX_TYPES_LINUX_DRM_SYNCOBJ_H
#define UMBRIELFX_TYPES_LINUX_DRM_SYNCOBJ_H

#include <stdbool.h>
#include <stdint.h>

struct wlr_drm_syncobj_timeline;
struct wlr_surface;
struct wlr_surface_state;

/**
 * Returns the release timeline of the surface's current linux-drm-syncobj
 * state and stores its point, or returns NULL when the surface has none.
 * wlroots keeps these fields private.
 */
struct wlr_drm_syncobj_timeline*
umbrielfx_linux_drm_syncobj_release_point(struct wlr_surface* surface, uint64_t* point);

/**
 * Returns the release timeline of the linux-drm-syncobj state that belongs to
 * one of the surface's states, its pending state or a cached state wlroots has
 * not applied yet, and stores its point. Returns NULL when that commit attached
 * no explicitly synchronized buffer.
 */
struct wlr_drm_syncobj_timeline* umbrielfx_linux_drm_syncobj_state_release_point(
    struct wlr_surface* surface, struct wlr_surface_state* surfaceState, uint64_t* point
);

/**
 * Returns the acquire timeline of the linux-drm-syncobj state that belongs to
 * one of the surface's states and stores its point, or returns NULL when that
 * commit attached no explicitly synchronized buffer.
 */
struct wlr_drm_syncobj_timeline* umbrielfx_linux_drm_syncobj_state_acquire_point(
    struct wlr_surface* surface, struct wlr_surface_state* surfaceState, uint64_t* point
);

/**
 * Clears the acquire and release points from the surface's pending
 * linux-drm-syncobj state, or returns false when it holds neither. The caller
 * takes both timeline references, each NULL when that point was not set.
 */
bool umbrielfx_linux_drm_syncobj_take_pending_points(
    struct wlr_surface* surface, struct wlr_drm_syncobj_timeline** acquireTimeline, uint64_t* acquirePoint,
    struct wlr_drm_syncobj_timeline** releaseTimeline, uint64_t* releasePoint
);

/**
 * Sets the points missing from the surface's pending linux-drm-syncobj state
 * and returns whether it set any. Either timeline may be NULL.
 */
bool umbrielfx_linux_drm_syncobj_fill_pending_points(
    struct wlr_surface* surface, struct wlr_drm_syncobj_timeline* acquireTimeline, uint64_t acquirePoint,
    struct wlr_drm_syncobj_timeline* releaseTimeline, uint64_t releasePoint
);

#endif
