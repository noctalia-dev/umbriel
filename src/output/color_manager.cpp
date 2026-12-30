#include "output/color_manager.h"

#include "color-management-v1-server-protocol.h"
#include "output/output.h"
#include "output/protocol_color_description.h"
#include "scene/desktop_outputs.h"
#include "scene/surface_colors.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {

#ifdef WP_COLOR_MANAGER_V1_CREATE_WINDOWS_BT2100_SINCE_VERSION
    constexpr uint32_t kProtocolVersion = WP_COLOR_MANAGER_V1_CREATE_WINDOWS_BT2100_SINCE_VERSION;
#else
    constexpr uint32_t kProtocolVersion = 2;
#endif
    constexpr uint32_t kDefaultSdrWhite = 203;

    // The compositor's working SDR encoding: every SDR frame is composed in it
    // and converted into the characterized output, so it is always renderable.
    ColorDescription workingDescription() { return outputColorDescription(nullptr, kDefaultSdrWhite); }

    void onDestroyRequest(wl_client* /*client*/, wl_resource* resource) { wl_resource_destroy(resource); }

    void onGetReferencedImageDescription(
        wl_client* /*client*/, wl_resource* resource, uint32_t /*id*/, wl_resource* /*reference*/
    ) {
      wl_resource_post_error(
          resource, WP_COLOR_MANAGER_V1_ERROR_UNSUPPORTED_FEATURE, "referenced image descriptions are unsupported"
      );
    }

  } // namespace

  struct ColorManager::ManagedOutput {
    ColorManager* manager = nullptr;
    wl_resource* resource = nullptr;
    wlr_output* output = nullptr;
    ColorDescription description;
    // Identity of the description record currently advertised, allocated on
    // the first fetch so repeated fetches of one record share it.
    uint64_t identity = 0;
    wl_listener commit{};
    wl_listener destroy{};
  };

  struct ColorManager::ManagedSurface {
    ColorManager* manager = nullptr;
    wl_resource* resource = nullptr;
    wlr_surface* surface = nullptr;
    wl_listener destroy{};
  };

  struct ColorManager::SurfaceFeedback {
    ColorManager* manager = nullptr;
    wl_resource* resource = nullptr;
    wlr_surface* surface = nullptr;
    ColorDescription preferred;
    uint64_t identity = 0;
    wl_listener destroy{};
  };

  ColorManager::ColorManager(
      wl_display* display, wlr_renderer* renderer, SurfaceColors& colors, const DesktopOutputs& outputs
  )
      : m_colors(colors), m_desktop(outputs) {
    if (!renderer->features.input_color_transform) {
      return;
    }
    m_supported = SupportedColors::fromRenderer(renderer);
    const auto& transferFunctions = m_supported.transferFunctions;
    const auto& primaries = m_supported.primaries;
    if (std::ranges::contains(transferFunctions, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ)
        && std::ranges::contains(transferFunctions, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR)
        && std::ranges::contains(primaries, WP_COLOR_MANAGER_V1_PRIMARIES_SRGB)
        && std::ranges::contains(primaries, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020)) {
      m_global = wl_global_create(display, &wp_color_manager_v1_interface, kProtocolVersion, this, onBind);
    }
  }

  ColorManager::~ColorManager() {
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
    while (!m_outputs.empty()) {
      ManagedOutput* output = *m_outputs.begin();
      wl_resource_set_user_data(output->resource, nullptr);
      forget(output);
    }
    while (!m_surfaces.empty()) {
      ManagedSurface* managed = *m_surfaces.begin();
      wlr_surface* surface = managed->surface;
      wl_resource_set_user_data(managed->resource, nullptr);
      forget(managed);
      m_colors.release(surface);
    }
    while (!m_feedbacks.empty()) {
      SurfaceFeedback* feedback = *m_feedbacks.begin();
      wl_resource_set_user_data(feedback->resource, nullptr);
      forget(feedback);
    }
  }

  ColorManager* ColorManager::from(wl_resource* resource) {
    return static_cast<ColorManager*>(wl_resource_get_user_data(resource));
  }

  void ColorManager::onBind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static const struct wp_color_manager_v1_interface implementation = {
        .destroy = onDestroyRequest,
        .get_output = onGetOutput,
        .get_surface = onGetSurface,
        .get_surface_feedback = onGetSurfaceFeedback,
        .create_icc_creator = [](wl_client*, wl_resource* manager,
                                 uint32_t newId) { from(manager)->m_iccCreators.create(manager, newId); },
        .create_parametric_creator =
            [](wl_client*, wl_resource* manager, uint32_t newId) {
              createParametricCreator(manager, newId, from(manager)->m_descriptions, from(manager)->m_supported);
            },
        .create_windows_scrgb = onCreateWindowsScrgb,
        .get_image_description = onGetReferencedImageDescription,
#ifdef WP_COLOR_MANAGER_V1_CREATE_WINDOWS_BT2100_SINCE_VERSION
        .create_windows_bt2100 = onCreateWindowsBt2100,
#endif
    };
    auto* manager = static_cast<ColorManager*>(data);
    wl_resource* resource =
        wl_resource_create(client, &wp_color_manager_v1_interface, std::min(version, kProtocolVersion), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &implementation, manager, nullptr);

    // feature.icc_v2_v4 gates exactly create_icc_creator
    // (color-management-v1.xml: "This request can be used when the
    // compositor advertises wp_color_manager_v1.feature.icc_v2_v4") and is
    // advertised only because the creator is fully implemented below.
    // Without lcms2 the parser rejects every profile, so advertising the
    // feature would promise an accept path that cannot exist.
#if UMBRIEL_HAS_LCMS2
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_ICC_V2_V4);
#endif
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC);
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_SET_MASTERING_DISPLAY_PRIMARIES);
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_SET_PRIMARIES);
    // feature.set_tf_power gates the parametric set_tf_power request
    // (xml: "This request can be used when the compositor advertises
    // wp_color_manager_v1.feature.set_tf_power"); advertised with the
    // request's implementation, the same vocabulary the ICC TRC fit uses.
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_SET_TF_POWER);
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_SET_LUMINANCES);
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_EXTENDED_TARGET_VOLUME);
    wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_WINDOWS_SCRGB);
#ifdef WP_COLOR_MANAGER_V1_CREATE_WINDOWS_BT2100_SINCE_VERSION
    if (wl_resource_get_version(resource) >= WP_COLOR_MANAGER_V1_CREATE_WINDOWS_BT2100_SINCE_VERSION) {
      wp_color_manager_v1_send_supported_feature(resource, WP_COLOR_MANAGER_V1_FEATURE_WINDOWS_BT2100);
    }
#endif
    wp_color_manager_v1_send_supported_intent(resource, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
    for (const uint32_t transferFunction : manager->m_supported.transferFunctions) {
      const uint32_t version = wl_resource_get_version(resource);
      const uint32_t wireTransferFunction = colorTransferFunctionToWire(transferFunction, version);
      if (wp_color_manager_v1_transfer_function_is_valid(wireTransferFunction, version)) {
        wp_color_manager_v1_send_supported_tf_named(resource, wireTransferFunction);
      }
    }
    for (const uint32_t namedPrimaries : manager->m_supported.primaries) {
      wp_color_manager_v1_send_supported_primaries_named(resource, namedPrimaries);
    }
    wp_color_manager_v1_send_done(resource);
  }

  void ColorManager::onCreateWindowsScrgb(wl_client* /*client*/, wl_resource* resource, uint32_t id) {
    ColorDescription description;
    description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR;
    description.data.primaries_named = WP_COLOR_MANAGER_V1_PRIMARIES_SRGB;
    description.luminances = {.min = 0.0F, .max = 10000.0F, .reference = 203.0F};
    // Windows-scRGB puts 1.0 at 80 cd/m², not at reference white. Only this constructor is absolute, so generic
    // extended-linear content stays reference-relative.
    description.luminanceMultiplier = 80.0F / 203.0F;
    description.absoluteLuminance = true;
    description.requiresHdrOutput = true;
    from(resource)->m_descriptions.createDefined(resource, id, description);
  }

  void ColorManager::onCreateWindowsBt2100(wl_client* /*client*/, wl_resource* resource, uint32_t id) {
    ColorDescription description;
    description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
    description.data.primaries_named = WP_COLOR_MANAGER_V1_PRIMARIES_BT2020;
    description.luminances = defaultColorLuminances(description.data.tf_named);
    description.requiresHdrOutput = true;
    from(resource)->m_descriptions.createDefined(resource, id, description);
  }

  void
  ColorManager::onGetOutput(wl_client* client, wl_resource* managerResource, uint32_t id, wl_resource* outputResource) {
    static const struct wp_color_management_output_v1_interface implementation = {
        .destroy = onDestroyRequest,
        .get_image_description = onOutputGetImageDescription,
    };
    ColorManager* manager = from(managerResource);
    wl_resource* resource = wl_resource_create(
        client, &wp_color_management_output_v1_interface, wl_resource_get_version(managerResource), id
    );
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &implementation, nullptr, onOutputResourceDestroy);

    wlr_output* output = wlr_output_from_resource(outputResource);
    if (output == nullptr) {
      return;
    }

    auto* managed = new ManagedOutput{
        .manager = manager,
        .resource = resource,
        .output = output,
        .description = manager->descriptionForOutput(output),
    };
    managed->commit.notify = onOutputCommit;
    wl_signal_add(&output->events.commit, &managed->commit);
    managed->destroy.notify = onOutputDestroy;
    wl_signal_add(&output->events.destroy, &managed->destroy);
    manager->m_outputs.insert(managed);
    wl_resource_set_user_data(resource, managed);
  }

  void ColorManager::onOutputGetImageDescription(wl_client* /*client*/, wl_resource* resource, uint32_t id) {
    auto* output = static_cast<ManagedOutput*>(wl_resource_get_user_data(resource));
    if (output == nullptr) {
      ImageDescriptions::createFailed(resource, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_NO_OUTPUT, "output was destroyed");
      return;
    }
    ColorManager* manager = output->manager;
    if (output->identity == 0) {
      output->identity = manager->m_descriptions.nextIdentity();
    }
    ImageDescriptions::createAdvertised(resource, id, manager->descriptionForOutput(output->output), output->identity);
  }

  void ColorManager::onOutputCommit(wl_listener* listener, void* /*data*/) {
    ManagedOutput* output = nullptr;
    output = wl_container_of(listener, output, commit);
    output->manager->updateOutputDescription(*output);
  }

  void ColorManager::onOutputDestroy(wl_listener* listener, void* /*data*/) {
    ManagedOutput* output = nullptr;
    output = wl_container_of(listener, output, destroy);
    wl_resource_set_user_data(output->resource, nullptr);
    forget(output);
  }

  void ColorManager::onOutputResourceDestroy(wl_resource* resource) {
    if (auto* output = static_cast<ManagedOutput*>(wl_resource_get_user_data(resource))) {
      forget(output);
    }
  }

  void ColorManager::forget(ManagedOutput* output) {
    wl_list_remove(&output->commit.link);
    wl_list_remove(&output->destroy.link);
    output->manager->m_outputs.erase(output);
    delete output;
  }

  void ColorManager::onGetSurface(
      wl_client* client, wl_resource* managerResource, uint32_t id, wl_resource* surfaceResource
  ) {
    static const struct wp_color_management_surface_v1_interface implementation = {
        .destroy = onDestroyRequest,
        .set_image_description = onSurfaceSetImageDescription,
        .unset_image_description = onSurfaceUnsetImageDescription,
    };
    ColorManager* manager = from(managerResource);
    wlr_surface* surface = wlr_surface_from_resource(surfaceResource);
    if (manager->m_colors.tracks(surface)) {
      wl_resource_post_error(
          managerResource, WP_COLOR_MANAGER_V1_ERROR_SURFACE_EXISTS,
          "wp_color_management_surface_v1 already exists for this surface"
      );
      return;
    }
    wl_resource* resource = wl_resource_create(
        client, &wp_color_management_surface_v1_interface, wl_resource_get_version(managerResource), id
    );
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    if (!manager->m_colors.track(surface)) {
      wl_resource_destroy(resource);
      wl_client_post_no_memory(client);
      return;
    }
    auto* managed = new ManagedSurface{.manager = manager, .resource = resource, .surface = surface};
    managed->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &managed->destroy);
    manager->m_surfaces.insert(managed);
    wl_resource_set_implementation(resource, &implementation, managed, onSurfaceResourceDestroy);
  }

  void ColorManager::onSurfaceSetImageDescription(
      wl_client* /*client*/, wl_resource* resource, wl_resource* imageDescription, uint32_t renderIntent
  ) {
    const auto* managed = static_cast<ManagedSurface*>(wl_resource_get_user_data(resource));
    if (managed == nullptr) {
      wl_resource_post_error(resource, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_INERT, "surface is inert");
      return;
    }
    if (renderIntent != WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL) {
      wl_resource_post_error(resource, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_RENDER_INTENT, "unsupported render intent");
      return;
    }
    const ColorDescription* description = ImageDescriptions::find(imageDescription);
    if (description == nullptr) {
      wl_resource_post_error(
          resource, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_IMAGE_DESCRIPTION, "image description is not ready"
      );
      return;
    }
    managed->manager->m_colors.stage(managed->surface, *description);
  }

  void ColorManager::onSurfaceUnsetImageDescription(wl_client* /*client*/, wl_resource* resource) {
    const auto* managed = static_cast<ManagedSurface*>(wl_resource_get_user_data(resource));
    if (managed == nullptr) {
      wl_resource_post_error(resource, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_INERT, "surface is inert");
      return;
    }
    managed->manager->m_colors.unstage(managed->surface);
  }

  // SurfaceColors drops the surface through its own listener.
  void ColorManager::onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ManagedSurface* managed = nullptr;
    managed = wl_container_of(listener, managed, destroy);
    wl_resource_set_user_data(managed->resource, nullptr);
    forget(managed);
  }

  void ColorManager::onSurfaceResourceDestroy(wl_resource* resource) {
    auto* managed = static_cast<ManagedSurface*>(wl_resource_get_user_data(resource));
    if (managed == nullptr) {
      return;
    }
    SurfaceColors& colors = managed->manager->m_colors;
    wlr_surface* surface = managed->surface;
    forget(managed);
    colors.release(surface);
  }

  void ColorManager::forget(ManagedSurface* surface) {
    wl_list_remove(&surface->destroy.link);
    surface->manager->m_surfaces.erase(surface);
    delete surface;
  }

  void ColorManager::onGetSurfaceFeedback(
      wl_client* client, wl_resource* managerResource, uint32_t id, wl_resource* surfaceResource
  ) {
    static const struct wp_color_management_surface_feedback_v1_interface implementation = {
        .destroy = onDestroyRequest,
        .get_preferred = onFeedbackGetPreferred,
        .get_preferred_parametric = onFeedbackGetPreferredParametric,
    };
    ColorManager* manager = from(managerResource);
    wl_resource* resource = wl_resource_create(
        client, &wp_color_management_surface_feedback_v1_interface, wl_resource_get_version(managerResource), id
    );
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wlr_surface* surface = wlr_surface_from_resource(surfaceResource);
    auto* feedback = new SurfaceFeedback{
        .manager = manager,
        .resource = resource,
        .surface = surface,
        .preferred = manager->preferredDescription(surface),
        .identity = manager->m_descriptions.nextIdentity(),
    };
    feedback->destroy.notify = onFeedbackSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &feedback->destroy);
    wl_resource_set_implementation(resource, &implementation, feedback, onFeedbackResourceDestroy);
    manager->m_feedbacks.insert(feedback);
  }

  void ColorManager::onFeedbackGetPreferred(wl_client* /*client*/, wl_resource* resource, uint32_t id) {
    const auto* feedback = static_cast<SurfaceFeedback*>(wl_resource_get_user_data(resource));
    if (feedback == nullptr) {
      wl_resource_post_error(resource, WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_ERROR_INERT, "surface is inert");
      return;
    }
    ImageDescriptions::createAdvertised(resource, id, feedback->preferred, feedback->identity);
  }

  // get_preferred_parametric promises a parametric description, and the info
  // batch of a parametric description must carry tf_power or tf_named. A
  // sampled panel curve that is not a power has neither, but the request
  // still owes an immediate ready (color-management-v1.xml inherits
  // get_preferred's contract): answer with the sRGB working encoding the
  // compositor converts into the characterized output. The ICC-backed
  // description remains available through get_preferred.
  void ColorManager::onFeedbackGetPreferredParametric(wl_client* /*client*/, wl_resource* resource, uint32_t id) {
    const auto* feedback = static_cast<SurfaceFeedback*>(wl_resource_get_user_data(resource));
    if (feedback == nullptr) {
      wl_resource_post_error(resource, WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_ERROR_INERT, "surface is inert");
      return;
    }
    if (parametricDescription(feedback->preferred)) {
      ImageDescriptions::createAdvertised(resource, id, feedback->preferred, feedback->identity);
      return;
    }
    // The substituted working encoding is a different description record
    // from the preferred one, so it cannot borrow that record's identity
    // (ready2: two records cannot share an id at once). One lazily allocated
    // id covers every answer that hands out this record.
    ColorManager* manager = feedback->manager;
    if (manager->m_workingIdentity == 0) {
      manager->m_workingIdentity = manager->m_descriptions.nextIdentity();
    }
    ImageDescriptions::createAdvertised(resource, id, workingDescription(), manager->m_workingIdentity);
  }

  void ColorManager::onFeedbackSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    SurfaceFeedback* feedback = nullptr;
    feedback = wl_container_of(listener, feedback, destroy);
    wl_resource_set_user_data(feedback->resource, nullptr);
    forget(feedback);
  }

  void ColorManager::onFeedbackResourceDestroy(wl_resource* resource) {
    if (auto* feedback = static_cast<SurfaceFeedback*>(wl_resource_get_user_data(resource))) {
      forget(feedback);
    }
  }

  void ColorManager::forget(SurfaceFeedback* feedback) {
    wl_list_remove(&feedback->destroy.link);
    feedback->manager->m_feedbacks.erase(feedback);
    delete feedback;
  }

  ColorDescription ColorManager::descriptionForOutput(wlr_output* output) const {
    const Output* managedOutput = Output::from(DesktopOutput::from(output));
    const float sdrWhite = managedOutput != nullptr ? managedOutput->sdrWhite() : kDefaultSdrWhite;
    const bool automaticHdr = managedOutput != nullptr && managedOutput->automaticHdrAvailable();
    // The description must name the encoding the frame is actually written
    // in. Only a staged gamut mapping makes the panel that encoding:
    // without one the renderer composes into sRGB and stages nothing, so the
    // panel characterization stays out of the description: advertising it
    // would make a client convert into an encoding we never produce.
    const bool panelDestination = managedOutput != nullptr && managedOutput->stagedSdrGamutTransform() != nullptr;
    ColorDescription description = outputColorDescription(output->image_description, sdrWhite, automaticHdr);
    if (panelDestination
        && managedOutput->panelProfile().colorimetry() == nullptr
        && managedOutput->panelProfile().iccStore()
        && description.data.tf_named != WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ) {
      description.data.tf_named = 0;
      description.iccOnly = true;
      description.iccProfile = managedOutput->panelProfile().iccStore();
      description.decodeTransform = managedOutput->panelProfile().decodeTransform();
      return description;
    }
    return characterizedOutputDescription(
        std::move(description), panelDestination ? managedOutput->panelProfile().colorimetry() : nullptr,
        panelDestination ? managedOutput->panelProfile().iccStore() : IccProfileStore{},
        panelDestination ? managedOutput->panelProfile().decodeTransform() : SharedColorTransform{}
    );
  }

  ColorDescription ColorManager::preferredDescription(wlr_surface* surface) const {
    wlr_output* preferred = nullptr;
    if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface)); view != nullptr) {
      if (DesktopOutput* output = view->currentOutput()) {
        preferred = output->wlr();
      }
    }
    // A surface crossing outputs may need HDR even when its main output is
    // SDR. Include subsurfaces and layer clients through actual membership.
    wlr_output* selected = nullptr;
    bool selectedHdr = false;
    wlr_surface_output* membership;
    wl_list_for_each(membership, &surface->current_outputs, link) {
      wlr_output* candidate = membership->output;
      const bool candidateHdr = descriptionForOutput(candidate).requiresHdrOutput;
      if (selected == nullptr || (!selectedHdr && candidateHdr) || (candidate == preferred && candidateHdr)) {
        selected = candidate;
        selectedHdr = candidateHdr;
      }
    }
    if (selected == nullptr) {
      selected = preferred != nullptr ? preferred : m_desktop.preferredWlr();
    }
    ColorDescription description = selected != nullptr ? descriptionForOutput(selected) : workingDescription();
    // Composing directly in a display LUT's encoded space is unnecessary:
    // clients can provide sRGB and let the compositor apply the same LUT.
    return description.iccOnly ? workingDescription() : description;
  }

  void ColorManager::updateOutputDescription(ManagedOutput& output) const {
    ColorDescription description = descriptionForOutput(output.output);
    if (colorDescriptionsEqual(description, output.description)) {
      return;
    }
    output.description = std::move(description);
    output.identity = 0;
    wp_color_management_output_v1_send_image_description_changed(output.resource);
    wlr_output_schedule_done(output.output);
  }

  void ColorManager::updatePreferredDescriptions() {
    for (ManagedOutput* output : m_outputs) {
      updateOutputDescription(*output);
    }
    for (SurfaceFeedback* feedback : m_feedbacks) {
      ColorDescription preferred = preferredDescription(feedback->surface);
      if (colorDescriptionsEqual(preferred, feedback->preferred)) {
        continue;
      }
      feedback->preferred = std::move(preferred);
      feedback->identity = m_descriptions.nextIdentity();
      if (wl_resource_get_version(feedback->resource)
          >= WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_PREFERRED_CHANGED2_SINCE_VERSION) {
        wp_color_management_surface_feedback_v1_send_preferred_changed2(
            feedback->resource, static_cast<uint32_t>(feedback->identity >> 32),
            static_cast<uint32_t>(feedback->identity)
        );
      } else {
        wp_color_management_surface_feedback_v1_send_preferred_changed(
            feedback->resource, static_cast<uint32_t>(feedback->identity)
        );
      }
    }
  }

} // namespace umbriel
