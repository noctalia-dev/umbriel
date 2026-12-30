#pragma once

#include "output/icc_creator.h"
#include "output/image_description.h"
#include "output/parametric_creator.h"

#include <cstdint>
#include <unordered_set>
#include <wayland-server-core.h>

struct wlr_output;
struct wlr_renderer;
struct wlr_surface;

namespace umbriel {

  class DesktopOutputs;
  class SurfaceColors;
  struct ColorDescription;

  // The wp_color_manager_v1 global and its per-output, per-surface and feedback objects. Publishes the colors of the
  // outputs and hands client descriptions to `SurfaceColors`.
  class ColorManager {
  public:
    // Advertises nothing when the renderer cannot convert surface colors or lacks a required encoding.
    ColorManager(wl_display* display, wlr_renderer* renderer, SurfaceColors& colors, const DesktopOutputs& outputs);
    ~ColorManager();

    ColorManager(const ColorManager&) = delete;
    ColorManager& operator=(const ColorManager&) = delete;

    bool advertised() const { return m_global != nullptr; }
    // Tells clients about every output and preferred description that changed.
    void updatePreferredDescriptions();

  private:
    struct ManagedOutput;
    struct ManagedSurface;
    struct SurfaceFeedback;

    static ColorManager* from(wl_resource* resource);
    static void onBind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void onCreateWindowsScrgb(wl_client* client, wl_resource* resource, uint32_t id);
    static void onCreateWindowsBt2100(wl_client* client, wl_resource* resource, uint32_t id);

    static void onGetOutput(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* outputResource);
    static void onOutputGetImageDescription(wl_client* client, wl_resource* resource, uint32_t id);
    static void onOutputCommit(wl_listener* listener, void* data);
    static void onOutputDestroy(wl_listener* listener, void* data);
    static void onOutputResourceDestroy(wl_resource* resource);
    static void forget(ManagedOutput* output);

    static void onGetSurface(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surfaceResource);
    static void onSurfaceSetImageDescription(
        wl_client* client, wl_resource* resource, wl_resource* imageDescription, uint32_t renderIntent
    );
    static void onSurfaceUnsetImageDescription(wl_client* client, wl_resource* resource);
    static void onSurfaceDestroy(wl_listener* listener, void* data);
    static void onSurfaceResourceDestroy(wl_resource* resource);
    static void forget(ManagedSurface* surface);

    static void
    onGetSurfaceFeedback(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surfaceResource);
    static void onFeedbackGetPreferred(wl_client* client, wl_resource* resource, uint32_t id);
    static void onFeedbackGetPreferredParametric(wl_client* client, wl_resource* resource, uint32_t id);
    static void onFeedbackSurfaceDestroy(wl_listener* listener, void* data);
    static void onFeedbackResourceDestroy(wl_resource* resource);
    static void forget(SurfaceFeedback* feedback);

    ColorDescription descriptionForOutput(wlr_output* output) const;
    ColorDescription preferredDescription(wlr_surface* surface) const;
    void updateOutputDescription(ManagedOutput& output) const;

    SurfaceColors& m_colors;
    const DesktopOutputs& m_desktop;
    SupportedColors m_supported;
    ImageDescriptions m_descriptions;
    IccCreators m_iccCreators{m_descriptions};
    wl_global* m_global = nullptr;
    // Identity of the working SDR encoding record (see the parametric answer).
    uint64_t m_workingIdentity = 0;
    std::unordered_set<ManagedOutput*> m_outputs;
    std::unordered_set<ManagedSurface*> m_surfaces;
    std::unordered_set<SurfaceFeedback*> m_feedbacks;
  };

} // namespace umbriel
