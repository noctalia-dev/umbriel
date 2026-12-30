#include "server/output_region_capture_protocol.h"

#include "scene/scene_roots.h"
#include "server/server.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <new>
#include <stdexcept>
#include <umbriel-output-region-capture-v1-server-protocol.h>
#include <utility>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/transform.h>
}

namespace umbriel {
  namespace {
    // One source per create_source request. It copies its rectangle out of each committed output buffer, the
    // same frames the plain output source sees, so capture exclusion and attach-render locking apply unchanged.
    struct RegionSource {
      wlr_ext_image_capture_source_v1 base{};
      Server* server = nullptr;
      wlr_output* output = nullptr;
      wl_event_loop* loop = nullptr;
      // Outline around the rectangle while a session runs, so the user sees what is shared. It sits outside the
      // rectangle, so the region's own capture never contains it. It is not excluded from other captures: excluded
      // nodes left stale outline pixels on DRM outputs after the share ended.
      wlr_scene_tree* frame = nullptr;
      std::array<wlr_scene_rect*, 4> edges{};
      // Output-local logical rectangle, as requested.
      wlr_box logical{};
      // The same rectangle in output buffer pixels, clipped to the output. Empty while the output is disabled.
      wlr_box buffer{};
      size_t started = 0;
      bool cursorsLocked = false;
      bool resourceAlive = false;
      bool destroying = false;
      wl_event_source* reap = nullptr;
      wl_listener outputCommit{};
      wl_listener outputDestroy{};
      wl_listener resourceDestroy{};
      wl_listener layoutChange{};
    };

    struct RegionFrameEvent {
      wlr_ext_image_capture_source_v1_frame_event base;
      wlr_buffer* buffer;
      timespec when;
    };

    void maybeReap(RegionSource* source);

    RegionSource* regionFromBase(wlr_ext_image_capture_source_v1* base) {
      RegionSource* source;
      source = wl_container_of(base, source, base);
      return source;
    }

    constexpr int kFrameWidth = 2;
    // The green the window-rule docs suggest for framing a cast target.
    constexpr float kFrameColor[4] = {0x40 / 255.0F, 0xC0 / 255.0F, 0x57 / 255.0F, 1.0F};

    // The requested rectangle clipped to the output, in output-local logical coordinates.
    wlr_box clippedLogical(const RegionSource* source) {
      int width = 0;
      int height = 0;
      wlr_output_effective_resolution(source->output, &width, &height);
      const wlr_box bounds{.x = 0, .y = 0, .width = width, .height = height};
      wlr_box clipped{};
      if (!wlr_box_intersection(&clipped, &source->logical, &bounds)) {
        return {};
      }
      return clipped;
    }

    void placeFrame(RegionSource* source) {
      if (source->frame == nullptr) {
        return;
      }
      const wlr_box box = clippedLogical(source);
      const wlr_output_layout_output* placement =
          wlr_output_layout_get(source->server->desktopOutputs().layout(), source->output);
      const bool visible = source->output->enabled && placement != nullptr && !wlr_box_empty(&box);
      wlr_scene_node_set_enabled(&source->frame->node, visible);
      if (!visible) {
        return;
      }
      wlr_scene_node_set_position(&source->frame->node, placement->x + box.x, placement->y + box.y);
      constexpr int w = kFrameWidth;
      const std::array<wlr_box, 4> edges{{
          {.x = -w, .y = -w, .width = box.width + 2 * w, .height = w},
          {.x = -w, .y = box.height, .width = box.width + 2 * w, .height = w},
          {.x = -w, .y = 0, .width = w, .height = box.height},
          {.x = box.width, .y = 0, .width = w, .height = box.height},
      }};
      for (size_t i = 0; i < edges.size(); ++i) {
        wlr_scene_node_set_position(&source->edges[i]->node, edges[i].x, edges[i].y);
        wlr_scene_rect_set_size(source->edges[i], edges[i].width, edges[i].height);
      }
    }

    void showFrame(RegionSource* source) {
      if (source->frame != nullptr) {
        return;
      }
      source->frame = wlr_scene_tree_create(source->server->sceneRoots().tree(SceneRoot::Overlays));
      if (source->frame == nullptr) {
        return;
      }
      for (wlr_scene_rect*& edge : source->edges) {
        edge = wlr_scene_rect_create(source->frame, 0, 0, kFrameColor);
      }
      placeFrame(source);
    }

    void hideFrame(RegionSource* source) {
      if (source->frame == nullptr) {
        return;
      }
      wlr_scene_node_destroy(&source->frame->node);
      source->frame = nullptr;
      source->edges = {};
    }

    void sourceStart(wlr_ext_image_capture_source_v1* base, bool withCursors) {
      RegionSource* source = regionFromBase(base);
      if (++source->started > 1) {
        return;
      }
      wlr_output_lock_attach_render(source->output, true);
      if (withCursors) {
        wlr_output_lock_software_cursors(source->output, true);
      }
      source->cursorsLocked = withCursors;
      showFrame(source);
    }

    void sourceStop(wlr_ext_image_capture_source_v1* base) {
      RegionSource* source = regionFromBase(base);
      if (source->started == 0 || --source->started > 0) {
        return;
      }
      wlr_output_lock_attach_render(source->output, false);
      if (source->cursorsLocked) {
        wlr_output_lock_software_cursors(source->output, false);
        source->cursorsLocked = false;
      }
      hideFrame(source);
      maybeReap(source);
    }

    void sourceRequestFrame(wlr_ext_image_capture_source_v1* base, bool scheduleFrame) {
      if (scheduleFrame) {
        wlr_output_update_needs_frame(regionFromBase(base)->output);
      }
    }

    void sourceCopyFrame(
        wlr_ext_image_capture_source_v1* base, wlr_ext_image_copy_capture_frame_v1* frame,
        wlr_ext_image_capture_source_v1_frame_event* baseEvent
    ) {
      RegionSource* source = regionFromBase(base);
      RegionFrameEvent* event;
      event = wl_container_of(baseEvent, event, base);
      const wlr_box box = source->buffer;
      wlr_buffer* dst = frame->buffer;
      if (dst->width != box.width || dst->height != box.height) {
        wlr_ext_image_copy_capture_frame_v1_fail(
            frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS
        );
        return;
      }
      wlr_renderer* renderer = source->output->renderer;
      wlr_texture* texture = wlr_texture_from_buffer(renderer, event->buffer);
      if (texture == nullptr) {
        wlr_ext_image_copy_capture_frame_v1_fail(frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN);
        return;
      }

      bool ok = false;
      auto reason = EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN;
      wlr_dmabuf_attributes dmabuf{};
      void* data = nullptr;
      uint32_t format = 0;
      size_t stride = 0;
      if (wlr_buffer_get_dmabuf(dst, &dmabuf)) {
        if (base->dmabuf_formats.len == 0) {
          reason = EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS;
        } else if (wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(renderer, dst, nullptr)) {
          wlr_render_texture_options options{};
          options.texture = texture;
          options.src_box = {
              .x = static_cast<double>(box.x),
              .y = static_cast<double>(box.y),
              .width = static_cast<double>(box.width),
              .height = static_cast<double>(box.height),
          };
          options.dst_box = {.x = 0, .y = 0, .width = box.width, .height = box.height};
          // Buffer damage is in the captured buffer's coordinates, which start at the rectangle's corner.
          options.clip = &frame->buffer_damage;
          options.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
          wlr_render_pass_add_texture(pass, &options);
          ok = wlr_render_pass_submit(pass);
        }
      } else if (wlr_buffer_begin_data_ptr_access(dst, WLR_BUFFER_DATA_PTR_ACCESS_WRITE, &data, &format, &stride)) {
        if (base->shm_formats_len == 0) {
          reason = EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS;
        } else {
          const wlr_texture_read_pixels_options options{
              .data = data,
              .format = format,
              .stride = static_cast<uint32_t>(stride),
              .dst_x = 0,
              .dst_y = 0,
              .src_box = box,
          };
          ok = wlr_texture_read_pixels(texture, &options);
        }
        wlr_buffer_end_data_ptr_access(dst);
      }
      wlr_texture_destroy(texture);
      if (!ok) {
        wlr_ext_image_copy_capture_frame_v1_fail(frame, reason);
        return;
      }
      wlr_ext_image_copy_capture_frame_v1_ready(frame, source->output->transform, &event->when);
    }

    // Region sources report no cursor metadata: positions would be output-relative, not rectangle-relative.
    // Clients that want the pointer ask for painted cursors instead.
    wlr_ext_image_capture_source_v1_cursor* sourceGetPointerCursor(wlr_ext_image_capture_source_v1*, wlr_seat*) {
      return nullptr;
    }

    const wlr_ext_image_capture_source_v1_interface kSourceImpl = {
        .start = sourceStart,
        .stop = sourceStop,
        .request_frame = sourceRequestFrame,
        .copy_frame = sourceCopyFrame,
        .get_pointer_cursor = sourceGetPointerCursor,
    };

    // Maps the logical rectangle to buffer pixels as the scene renders boxes, scaling before transforming, so the
    // crop meets the outline on the same pixel edge at any scale and transform.
    void updateBufferBox(RegionSource* source) {
      wlr_output* output = source->output;
      source->buffer = {};
      if (!output->enabled) {
        return;
      }
      const wlr_box clipped = clippedLogical(source);
      if (wlr_box_empty(&clipped)) {
        return;
      }
      int width = 0;
      int height = 0;
      wlr_output_transformed_resolution(output, &width, &height);
      const double scale = output->scale;
      const int x0 = std::clamp(static_cast<int>(std::lround(clipped.x * scale)), 0, width);
      const int y0 = std::clamp(static_cast<int>(std::lround(clipped.y * scale)), 0, height);
      const int x1 = std::clamp(static_cast<int>(std::lround((clipped.x + clipped.width) * scale)), 0, width);
      const int y1 = std::clamp(static_cast<int>(std::lround((clipped.y + clipped.height) * scale)), 0, height);
      if (x1 <= x0 || y1 <= y0) {
        return;
      }
      wlr_box pixels{.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0};
      wlr_box_transform(&pixels, &pixels, wlr_output_transform_invert(output->transform), width, height);
      source->buffer = pixels;
    }

    // Takes the output's formats from its swapchain, as the plain output source does, with the rectangle's size.
    void updateConstraints(RegionSource* source) {
      wlr_output* output = source->output;
      if (!output->enabled || wlr_box_empty(&source->buffer)) {
        return;
      }
      if (!wlr_output_configure_primary_swapchain(output, nullptr, &output->swapchain)) {
        return;
      }
      wlr_ext_image_capture_source_v1 scratch;
      wlr_ext_image_capture_source_v1_init(&scratch, &kSourceImpl);
      if (wlr_ext_image_capture_source_v1_set_constraints_from_swapchain(
              &scratch, output->swapchain, output->renderer
          )) {
        std::swap(source->base.shm_formats, scratch.shm_formats);
        std::swap(source->base.shm_formats_len, scratch.shm_formats_len);
        std::swap(source->base.dmabuf_formats, scratch.dmabuf_formats);
        source->base.dmabuf_device = scratch.dmabuf_device;
        source->base.width = static_cast<uint32_t>(source->buffer.width);
        source->base.height = static_cast<uint32_t>(source->buffer.height);
      }
      // Frees the formats the swap replaced.
      wlr_ext_image_capture_source_v1_finish(&scratch);
      wl_signal_emit_mutable(&source->base.events.constraints_update, nullptr);
    }

    void destroySource(RegionSource* source) {
      source->destroying = true;
      if (source->reap != nullptr) {
        wl_event_source_remove(source->reap);
        source->reap = nullptr;
      }
      if (source->resourceAlive) {
        wl_list_remove(&source->resourceDestroy.link);
        source->resourceAlive = false;
      }
      wl_list_remove(&source->outputCommit.link);
      wl_list_remove(&source->outputDestroy.link);
      wl_list_remove(&source->layoutChange.link);
      // Sessions end on the destroy signal this emits; their stop calls still find the source intact.
      wlr_ext_image_capture_source_v1_finish(&source->base);
      hideFrame(source);
      delete source;
    }

    void onLayoutChange(wl_listener* listener, void*) {
      RegionSource* source;
      source = wl_container_of(listener, source, layoutChange);
      placeFrame(source);
    }

    void onReap(void* data) {
      auto* source = static_cast<RegionSource*>(data);
      source->reap = nullptr;
      if (!source->resourceAlive && source->started == 0) {
        destroySource(source);
      }
    }

    // Sessions keep using a source after the client destroys its handle, so it goes only once both are gone.
    // Deferred: stop runs inside wlroots' session teardown, which still touches the source afterwards.
    void maybeReap(RegionSource* source) {
      if (source->destroying || source->resourceAlive || source->started > 0 || source->reap != nullptr) {
        return;
      }
      source->reap = wl_event_loop_add_idle(source->loop, onReap, source);
    }

    void onResourceDestroy(wl_listener* listener, void*) {
      RegionSource* source;
      source = wl_container_of(listener, source, resourceDestroy);
      wl_list_remove(&source->resourceDestroy.link);
      source->resourceAlive = false;
      maybeReap(source);
    }

    void onOutputDestroy(wl_listener* listener, void*) {
      RegionSource* source;
      source = wl_container_of(listener, source, outputDestroy);
      destroySource(source);
    }

    void onOutputCommit(wl_listener* listener, void* data) {
      RegionSource* source;
      source = wl_container_of(listener, source, outputCommit);
      const auto* event = static_cast<wlr_output_event_commit*>(data);
      const uint32_t committed = event->state->committed;

      constexpr uint32_t kGeometry = WLR_OUTPUT_STATE_MODE
          | WLR_OUTPUT_STATE_SCALE
          | WLR_OUTPUT_STATE_TRANSFORM
          | WLR_OUTPUT_STATE_ENABLED
          | WLR_OUTPUT_STATE_RENDER_FORMAT;
      if ((committed & kGeometry) != 0) {
        updateBufferBox(source);
        if (source->output->enabled && wlr_box_empty(&source->buffer)) {
          // The rectangle left the output; its sessions stop.
          destroySource(source);
          return;
        }
        updateConstraints(source);
        placeFrame(source);
      }

      if ((committed & WLR_OUTPUT_STATE_BUFFER) == 0 || wlr_box_empty(&source->buffer)) {
        return;
      }
      const wlr_box& box = source->buffer;
      pixman_region32_t damage;
      if ((committed & WLR_OUTPUT_STATE_DAMAGE) != 0) {
        pixman_region32_init(&damage);
        pixman_region32_intersect_rect(
            &damage, &event->state->damage, box.x, box.y, static_cast<unsigned>(box.width),
            static_cast<unsigned>(box.height)
        );
      } else {
        pixman_region32_init_rect(
            &damage, box.x, box.y, static_cast<unsigned>(box.width), static_cast<unsigned>(box.height)
        );
      }
      pixman_region32_translate(&damage, -box.x, -box.y);
      // Emitted even without damage here: a session with older pending damage copies on the next frame.
      RegionFrameEvent frameEvent{
          .base = {.damage = &damage},
          .buffer = event->state->buffer,
          .when = event->when,
      };
      wl_signal_emit_mutable(&source->base.events.frame, &frameEvent.base);
      pixman_region32_fini(&damage);
    }

    void destroyManager(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void createSource(
        wl_client* client, wl_resource* manager, uint32_t id, wl_resource* outputResource, int32_t x, int32_t y,
        int32_t width, int32_t height
    ) {
      if (width <= 0 || height <= 0) {
        wl_resource_post_error(
            manager, UMBRIEL_OUTPUT_REGION_CAPTURE_MANAGER_V1_ERROR_INVALID_SIZE,
            "region width and height must be positive"
        );
        return;
      }
      auto* server = static_cast<Server*>(wl_resource_get_user_data(manager));
      wlr_output* output = wlr_output_from_resource(outputResource);
      RegionSource* source = nullptr;
      if (output != nullptr) {
        source = new (std::nothrow) RegionSource{};
        if (source == nullptr) {
          wl_client_post_no_memory(client);
          return;
        }
        wlr_ext_image_capture_source_v1_init(&source->base, &kSourceImpl);
        source->server = server;
        source->output = output;
        source->loop = wl_display_get_event_loop(server->display());
        // Keeps x + width and y + height within int for the box math.
        width = static_cast<int32_t>(std::min<int64_t>(width, int64_t{INT32_MAX} - x));
        height = static_cast<int32_t>(std::min<int64_t>(height, int64_t{INT32_MAX} - y));
        source->logical = {.x = x, .y = y, .width = width, .height = height};
        updateBufferBox(source);
        if (output->enabled && wlr_box_empty(&source->buffer)) {
          // Off the output: hand out an inert source, whose sessions stop at once. A disabled output keeps a live
          // source that gets its constraints once the output is enabled.
          wlr_ext_image_capture_source_v1_finish(&source->base);
          delete source;
          source = nullptr;
        } else {
          source->outputCommit.notify = onOutputCommit;
          wl_signal_add(&output->events.commit, &source->outputCommit);
          source->outputDestroy.notify = onOutputDestroy;
          wl_signal_add(&output->events.destroy, &source->outputDestroy);
          source->layoutChange.notify = onLayoutChange;
          wl_signal_add(&server->desktopOutputs().layout()->events.change, &source->layoutChange);
          updateConstraints(source);
        }
      }

      if (!wlr_ext_image_capture_source_v1_create_resource(source != nullptr ? &source->base : nullptr, client, id)) {
        if (source != nullptr) {
          destroySource(source);
        }
        return;
      }
      if (source != nullptr) {
        wl_resource* resource = wl_client_get_object(client, id);
        source->resourceDestroy.notify = onResourceDestroy;
        wl_resource_add_destroy_listener(resource, &source->resourceDestroy);
        source->resourceAlive = true;
      }
    }

    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
      wl_resource* resource = wl_resource_create(
          client, &umbriel_output_region_capture_manager_v1_interface, static_cast<int>(version), id
      );
      if (resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      static const struct umbriel_output_region_capture_manager_v1_interface implementation = {
          .destroy = destroyManager,
          .create_source = createSource,
      };
      wl_resource_set_implementation(resource, &implementation, data, nullptr);
    }
  } // namespace

  OutputRegionCaptureProtocol::OutputRegionCaptureProtocol(Server& server) {
    m_global = wl_global_create(
        server.display(), &umbriel_output_region_capture_manager_v1_interface, 1, &server, bindManager
    );
    if (m_global == nullptr) {
      throw std::runtime_error("failed to create output-region-capture protocol global");
    }
  }

  OutputRegionCaptureProtocol::~OutputRegionCaptureProtocol() {
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }

  wlr_output* OutputRegionCaptureProtocol::outputFromSource(wlr_ext_image_capture_source_v1* source) {
    if (source == nullptr || source->impl != &kSourceImpl) {
      return nullptr;
    }
    return regionFromBase(source)->output;
  }
} // namespace umbriel
