#include "render/egl_gbm.h"

#include <assert.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdlib.h>
#include <unistd.h>
#include <wlr/util/log.h>

bool egl_gbm_init(struct wlr_egl* egl, int drm_fd, bool allow_software) {
  if (!egl->exts.KHR_platform_gbm) {
    wlr_log(WLR_DEBUG, "KHR_platform_gbm not supported");
    return false;
  }

  int gbm_fd = open_render_node(drm_fd);
  if (gbm_fd < 0) {
    wlr_log(WLR_ERROR, "Failed to open DRM render node");
    return false;
  }

  egl->gbm_device = gbm_create_device(gbm_fd);
  if (!egl->gbm_device) {
    close(gbm_fd);
    wlr_log(WLR_ERROR, "Failed to create GBM device");
    return false;
  }

  if (egl_init(egl, EGL_PLATFORM_GBM_KHR, egl->gbm_device, allow_software)) {
    wlr_log(WLR_DEBUG, "Using EGL_PLATFORM_GBM_KHR");
    return true;
  }

  gbm_device_destroy(egl->gbm_device);
  egl->gbm_device = NULL;
  close(gbm_fd);
  return false;
}

struct wlr_egl* wlr_egl_create_with_drm_fd_gbm(int drm_fd) {
  assert(drm_fd >= 0);

  struct wlr_egl* egl = egl_create();
  if (egl == NULL) {
    wlr_log(WLR_ERROR, "Failed to create EGL context");
    return NULL;
  }
  egl->drm_fd_strategy = WLR_EGL_DRM_FD_GBM_EXACT;

  if (egl_gbm_init(egl, drm_fd, false)) {
    return egl;
  }

  wlr_log(WLR_ERROR, "Failed to initialize EGL context through GBM");
  free(egl);
  eglReleaseThread();
  return NULL;
}

int egl_gbm_dup_drm_fd(struct wlr_egl* egl) {
  if (egl->gbm_device == NULL) {
    return -1;
  }

  int fd = fcntl(gbm_device_get_fd(egl->gbm_device), F_DUPFD_CLOEXEC, 0);
  if (fd < 0) {
    wlr_log_errno(WLR_ERROR, "Failed to dup GBM FD");
  }
  return fd;
}
