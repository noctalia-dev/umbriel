#pragma once

#include <cstdint>
#include <drm_fourcc.h>
#include <gbm.h>

namespace harness {

  // A CPU-mappable linear buffer object the compositor can import. NVIDIA's GBM refuses GBM_BO_USE_LINEAR together
  // with GBM_BO_USE_RENDERING but accepts an explicit linear modifier, which Mesa drivers with modifier support accept
  // as well; the flag pair stays the fallback for a driver without modifiers.
  inline gbm_bo* createLinearBo(gbm_device* gbm, uint32_t width, uint32_t height, uint32_t format) {
    constexpr uint64_t kLinear = DRM_FORMAT_MOD_LINEAR;
    gbm_bo* bo = gbm_bo_create_with_modifiers2(gbm, width, height, format, &kLinear, 1, 0);
    if (bo == nullptr) {
      bo = gbm_bo_create(gbm, width, height, format, GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
    }
    return bo;
  }

} // namespace harness
