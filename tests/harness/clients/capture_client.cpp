// Captures outputs or a foreign toplevel through ext-image-copy-capture and prints every delivered frame and its size.
// One process can hold a cursor session on one output and a pixel-only session on another
// over a single connection, matching a portal process, so a same-client mixed capture can
// be regression-tested. Without --cursor the primary target is the pixel-only consumer; with --cursor it also creates
// a cursor session, the consumer whose cursor metadata only reaches a recording through a delivered main frame. The
// metadata payloads themselves are not asserted here: a headless backend has no DRM plane, so its cursor source
// always reports "no cursor". That is the running-session matrix; what the compositor's gate reads is the cursor
// session's attachment to a source, which is why both roles run in this one client.
// CAPTURE_CONTROL enables stdin sync, scale, pause, release, resume, and protocol-test commands.
// CAPTURE_DEFER_START discovers the target without requesting a source; CAPTURE_KEEP_CLOSED_SCALE retains a closed
// controller for protocol-error testing.
// --region X,Y,W,H captures that logical rectangle of the output through umbriel-output-region-capture-v1.
// --window selects a toplevel identifier; --dmabuf uses a client-owned GBM buffer instead of shared memory, linear
// whenever the compositor offers that layout.
// CAPTURE_PROBES="x y ..." logs the RGB value at each point on every delivered frame.
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linear_bo.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "umbriel-capture-scale-v1-client-protocol.h"
#include "umbriel-output-region-capture-v1-client-protocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <optional>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>
#include <xf86drm.h>

namespace {
  // One capture role; a process runs one or two of these over its single wl_display connection.
  struct Target {
    std::string label;
    wl_output* output = nullptr;
    ext_image_capture_source_v1* source = nullptr;
    ext_image_copy_capture_session_v1* session = nullptr;
    umbriel_capture_scale_v1* captureScale = nullptr;
    ext_image_copy_capture_frame_v1* frame = nullptr;
    wl_buffer* buffer = nullptr;
    gbm_device* gbm = nullptr;
    gbm_bo* bo = nullptr;
    // Whether `bo` has the linear layout, which GBM must be able to map for the probes.
    bool boLinear = false;
    int drmFd = -1;
    dev_t dmabufDevice = 0;
    dev_t gbmDevice = 0;
    std::vector<std::pair<uint32_t, uint64_t>> dmabufFormats;
    void* pixels = MAP_FAILED;
    size_t pixelsSize = 0;
    std::string_view wantedOutput;
    std::string_view wantedWindow;
    ext_foreign_toplevel_handle_v1* toplevel = nullptr;
    bool wantCursor = false;
    bool wantCaptureScale = false;
    std::optional<std::array<int32_t, 4>> region;
    bool wantDmabuf = false;
    double captureScaleFactor = 1.0;
    bool started = false;
    // Separate from `started`: session's done event arrive after startCapture() set it.
    bool announced = false;
    bool stopped = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bufferWidth = 0;
    uint32_t bufferHeight = 0;
    uint32_t frameWidth = 0;
    uint32_t frameHeight = 0;
    uint32_t format = 0;
    uint32_t frames = 0;
    uint32_t damage = 0;
  };

  struct State {
    wl_display* display = nullptr;
    wl_shm* shm = nullptr;
    zwp_linux_dmabuf_v1* dmabuf = nullptr;
    wl_pointer* pointer = nullptr;
    ext_output_image_capture_source_manager_v1* sourceManager = nullptr;
    ext_foreign_toplevel_image_capture_source_manager_v1* windowSourceManager = nullptr;
    ext_image_copy_capture_manager_v1* copyManager = nullptr;
    umbriel_capture_scale_manager_v1* captureScaleManager = nullptr;
    umbriel_output_region_capture_manager_v1* regionManager = nullptr;
    Target primary;
    Target pixel;
    std::vector<std::array<uint32_t, 2>> probes;
  } state;

  void printLine(std::string_view text) {
    std::println("{}", text);
    std::fflush(stdout);
  }

  void printTarget(const Target& target, std::string_view text) {
    std::println("{} {}", text, target.label);
    std::fflush(stdout);
  }

  bool pixelWanted() { return !state.pixel.wantedOutput.empty(); }

  void outputName(void*, wl_output* output, const char* name) {
    const std::string_view entry(name);
    if (state.primary.wantedWindow.empty()
        && state.primary.output == nullptr
        && (state.primary.wantedOutput.empty() || state.primary.wantedOutput == name)) {
      state.primary.output = output;
      state.primary.label = name;
    }
    if (state.pixel.output == nullptr && !state.pixel.wantedOutput.empty() && state.pixel.wantedOutput == entry) {
      state.pixel.output = output;
      state.pixel.label = name;
    }
  }

  void
  outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
  void outputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
  void outputDone(void*, wl_output*) {}
  void outputScale(void*, wl_output*, int32_t) {}
  void outputDescription(void*, wl_output*, const char*) {}
  constexpr wl_output_listener kOutputListener = {
      .geometry = outputGeometry,
      .mode = outputMode,
      .done = outputDone,
      .scale = outputScale,
      .name = outputName,
      .description = outputDescription,
  };

  void seatCapabilities(void*, wl_seat* seat, uint32_t capabilities) {
    if (state.primary.wantCursor && state.pointer == nullptr && (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0) {
      state.pointer = wl_seat_get_pointer(seat);
    }
  }
  void seatName(void*, wl_seat*, const char*) {}
  constexpr wl_seat_listener kSeatListener = {.capabilities = seatCapabilities, .name = seatName};

  void requestFrame(Target& target);

  void frameTransform(void*, ext_image_copy_capture_frame_v1*, uint32_t) {}
  void frameDamage(void* data, ext_image_copy_capture_frame_v1*, int32_t, int32_t, int32_t, int32_t) {
    static_cast<Target*>(data)->damage++;
  }
  void framePresentationTime(void*, ext_image_copy_capture_frame_v1*, uint32_t, uint32_t, uint32_t) {}
  void frameReady(void* data, ext_image_copy_capture_frame_v1* frame) {
    auto& target = *static_cast<Target*>(data);
    target.frames++;
    std::println(
        "frame {} {} damage {} size {} {}", target.label, target.frames, target.damage, target.frameWidth,
        target.frameHeight
    );
    for (const auto& point : state.probes) {
      uint32_t stride = target.bufferWidth * 4;
      void* mapData = nullptr;
      void* pixels = target.pixels;
      if (target.bo != nullptr) {
        pixels = gbm_bo_map(
            target.bo, 0, 0, target.bufferWidth, target.bufferHeight, GBM_BO_TRANSFER_READ, &stride, &mapData
        );
      }
      // A buffer in the renderer's own layout may not map for the client; a linear one that does not map is a failure.
      if (target.bo != nullptr && !target.boLinear && pixels == nullptr) {
        printTarget(target, "probe-unmappable");
        continue;
      }
      if (pixels == MAP_FAILED
          || pixels == nullptr
          || point[0] >= target.frameWidth
          || point[1] >= target.frameHeight
          || target.frameWidth != target.bufferWidth
          || target.frameHeight != target.bufferHeight) {
        printTarget(target, "probe-outside-buffer");
        if (mapData != nullptr) {
          gbm_bo_unmap(target.bo, mapData);
        }
        continue;
      }
      const auto* row = static_cast<const uint8_t*>(pixels) + point[1] * stride;
      uint32_t rgb = reinterpret_cast<const uint32_t*>(row)[point[0]] & 0xFFFFFFU;
      if (mapData != nullptr) {
        gbm_bo_unmap(target.bo, mapData);
      }
      switch (target.wantDmabuf ? static_cast<uint32_t>(WL_SHM_FORMAT_XRGB8888) : target.format) {
      case WL_SHM_FORMAT_ARGB8888:
      case WL_SHM_FORMAT_XRGB8888:
        break;
      case WL_SHM_FORMAT_ABGR8888:
      case WL_SHM_FORMAT_XBGR8888:
        rgb = ((rgb & 0xFFU) << 16) | (rgb & 0xFF00U) | ((rgb >> 16) & 0xFFU);
        break;
      default:
        printTarget(target, "probe-unsupported-format");
        continue;
      }
      std::println("probe {} frame={} x={} y={} rgb={:06x}", target.label, target.frames, point[0], point[1], rgb);
    }
    std::fflush(stdout);
    ext_image_copy_capture_frame_v1_destroy(frame);
    target.frame = nullptr;
    requestFrame(target);
  }
  void frameFailed(void* data, ext_image_copy_capture_frame_v1* frame, uint32_t reason) {
    auto& target = *static_cast<Target*>(data);
    std::println("failed {} {}", target.label, reason);
    std::fflush(stdout);
    ext_image_copy_capture_frame_v1_destroy(frame);
    target.frame = nullptr;
    if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
      target.stopped = true;
    }
    requestFrame(target);
  }
  constexpr ext_image_copy_capture_frame_v1_listener kFrameListener = {
      .transform = frameTransform,
      .damage = frameDamage,
      .presentation_time = framePresentationTime,
      .ready = frameReady,
      .failed = frameFailed,
  };

  void createBuffer(Target& target) {
    if (state.shm == nullptr || target.width == 0 || target.height == 0) {
      return;
    }
    if (target.buffer != nullptr
        && target.bufferWidth == target.width
        && target.bufferHeight == target.height
        && (!target.wantDmabuf
            || (target.gbmDevice == target.dmabufDevice
                && std::ranges::find(
                       target.dmabufFormats,
                       std::pair<uint32_t, uint64_t>{GBM_FORMAT_XRGB8888, gbm_bo_get_modifier(target.bo)}
                   ) != target.dmabufFormats.end()))) {
      return;
    }
    if (target.buffer != nullptr) {
      wl_buffer_destroy(target.buffer);
      target.buffer = nullptr;
      if (target.pixels != MAP_FAILED) {
        munmap(target.pixels, target.pixelsSize);
        target.pixels = MAP_FAILED;
      }
      if (target.bo != nullptr) {
        gbm_bo_destroy(target.bo);
        target.bo = nullptr;
      }
    }
    if (target.wantDmabuf) {
      if (target.gbm != nullptr && target.gbmDevice != target.dmabufDevice) {
        gbm_device_destroy(target.gbm);
        target.gbm = nullptr;
        close(target.drmFd);
        target.drmFd = -1;
      }
      drmDevice* device = nullptr;
      if (state.dmabuf == nullptr
          || target.dmabufDevice == 0
          || drmGetDeviceFromDevId(target.dmabufDevice, 0, &device) != 0) {
        printTarget(target, "dmabuf-device-failed");
        std::exit(1);
      }
      if (target.gbm == nullptr && (device->available_nodes & (1 << DRM_NODE_RENDER)) != 0) {
        target.drmFd = open(device->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC);
        if (target.drmFd >= 0) {
          target.gbm = gbm_create_device(target.drmFd);
          target.gbmDevice = target.dmabufDevice;
        }
      }
      drmFreeDevice(&device);
      if (target.gbm == nullptr) {
        printTarget(target, "dmabuf-gbm-failed");
        std::exit(1);
      }
      // A linear buffer keeps the probes mappable. A renderer that cannot draw into one, such as NVIDIA's EGL,
      // advertises only its own layouts, and the buffer takes one of those the way a screencast client's does.
      std::vector<uint64_t> modifiers;
      for (const auto& [format, modifier] : target.dmabufFormats) {
        if (format == GBM_FORMAT_XRGB8888 && modifier != DRM_FORMAT_MOD_INVALID) {
          modifiers.push_back(modifier);
        }
      }
      target.boLinear = modifiers.empty() || std::ranges::contains(modifiers, DRM_FORMAT_MOD_LINEAR);
      if (target.boLinear) {
        target.bo = harness::createLinearBo(target.gbm, target.width, target.height, GBM_FORMAT_XRGB8888);
      } else {
        target.bo = gbm_bo_create_with_modifiers2(
            target.gbm, target.width, target.height, GBM_FORMAT_XRGB8888, modifiers.data(),
            static_cast<unsigned int>(modifiers.size()), 0
        );
      }
      if (target.bo == nullptr) {
        printTarget(target, "dmabuf-allocation-failed");
        std::exit(1);
      }
      const uint64_t modifier = gbm_bo_get_modifier(target.bo);
      if (std::ranges::find(target.dmabufFormats, std::pair<uint32_t, uint64_t>{GBM_FORMAT_XRGB8888, modifier})
          == target.dmabufFormats.end()) {
        printTarget(target, "dmabuf-format-not-advertised");
        std::exit(1);
      }
      const int fd = gbm_bo_get_fd(target.bo);
      if (fd < 0) {
        printTarget(target, "dmabuf-export-failed");
        std::exit(1);
      }
      zwp_linux_buffer_params_v1* params = zwp_linux_dmabuf_v1_create_params(state.dmabuf);
      zwp_linux_buffer_params_v1_add(
          params, fd, 0, gbm_bo_get_offset(target.bo, 0), gbm_bo_get_stride(target.bo),
          static_cast<uint32_t>(modifier >> 32), static_cast<uint32_t>(modifier)
      );
      close(fd);
      target.buffer = zwp_linux_buffer_params_v1_create_immed(
          params, static_cast<int32_t>(target.width), static_cast<int32_t>(target.height), GBM_FORMAT_XRGB8888, 0
      );
      zwp_linux_buffer_params_v1_destroy(params);
      target.bufferWidth = target.width;
      target.bufferHeight = target.height;
      printTarget(target, "dmabuf-buffer");
      return;
    }
    const int stride = static_cast<int>(target.width) * 4;
    const std::size_t size = static_cast<std::size_t>(stride) * target.height;
    const int fd = memfd_create("capture-buffer", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0) {
      printTarget(target, "buffer-failed");
      std::exit(1);
    }
    if (!state.probes.empty()) {
      target.pixels = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
      target.pixelsSize = size;
      if (target.pixels == MAP_FAILED) {
        printTarget(target, "probe-map-failed");
        std::exit(1);
      }
    }
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(size));
    target.buffer = wl_shm_pool_create_buffer(
        pool, 0, static_cast<int>(target.width), static_cast<int>(target.height), stride,
        target.format != 0 ? target.format : static_cast<std::uint32_t>(WL_SHM_FORMAT_ARGB8888)
    );
    wl_shm_pool_destroy(pool);
    close(fd);
    target.bufferWidth = target.width;
    target.bufferHeight = target.height;
  }

  void requestFrame(Target& target) {
    if (target.stopped || target.session == nullptr || target.buffer == nullptr || target.frame != nullptr) {
      return;
    }
    target.damage = 0;
    target.frameWidth = target.bufferWidth;
    target.frameHeight = target.bufferHeight;
    target.frame = ext_image_copy_capture_session_v1_create_frame(target.session);
    ext_image_copy_capture_frame_v1_add_listener(target.frame, &kFrameListener, &target);
    ext_image_copy_capture_frame_v1_attach_buffer(target.frame, target.buffer);
    ext_image_copy_capture_frame_v1_capture(target.frame);
  }

  void sessionBufferSize(void* data, ext_image_copy_capture_session_v1*, uint32_t width, uint32_t height) {
    auto& target = *static_cast<Target*>(data);
    target.dmabufFormats.clear();
    target.width = width;
    target.height = height;
  }
  void sessionShmFormat(void* data, ext_image_copy_capture_session_v1*, uint32_t format) {
    auto& target = *static_cast<Target*>(data);
    if (target.format == 0) {
      target.format = format;
    }
  }

  void sessionDmabufDevice(void* data, ext_image_copy_capture_session_v1*, wl_array* device) {
    auto& target = *static_cast<Target*>(data);
    if (device->size == sizeof(target.dmabufDevice)) {
      std::memcpy(&target.dmabufDevice, device->data, device->size);
    }
  }
  void sessionDmabufFormat(void* data, ext_image_copy_capture_session_v1*, uint32_t format, wl_array* modifiers) {
    auto& target = *static_cast<Target*>(data);
    for (size_t offset = 0; offset + sizeof(uint64_t) <= modifiers->size; offset += sizeof(uint64_t)) {
      uint64_t modifier;
      std::memcpy(&modifier, static_cast<const uint8_t*>(modifiers->data) + offset, sizeof(modifier));
      target.dmabufFormats.emplace_back(format, modifier);
    }
  }
  void sessionDone(void* data, ext_image_copy_capture_session_v1*) {
    auto& target = *static_cast<Target*>(data);
    std::println("constraints {} {} {}", target.label, target.width, target.height);
    std::fflush(stdout);
    if (!target.announced) {
      target.announced = true;
      printTarget(target, "session-ready");
    }
    createBuffer(target);
    requestFrame(target);
  }
  void sessionStopped(void* data, ext_image_copy_capture_session_v1*) {
    auto& target = *static_cast<Target*>(data);
    target.stopped = true;
    printTarget(target, "session-stopped");
  }
  constexpr ext_image_copy_capture_session_v1_listener kSessionListener = {
      .buffer_size = sessionBufferSize,
      .shm_format = sessionShmFormat,
      .dmabuf_device = sessionDmabufDevice,
      .dmabuf_format = sessionDmabufFormat,
      .done = sessionDone,
      .stopped = sessionStopped,
  };

  void captureScaleClosed(void* data, umbriel_capture_scale_v1* captureScale) {
    auto& target = *static_cast<Target*>(data);
    if (std::getenv("CAPTURE_KEEP_CLOSED_SCALE") != nullptr) {
      printTarget(target, "scale-closed");
      return;
    }
    umbriel_capture_scale_v1_destroy(captureScale);
    target.captureScale = nullptr;
  }
  constexpr umbriel_capture_scale_v1_listener kCaptureScaleListener = {.closed = captureScaleClosed};

  void startCapture(Target& target) {
    if (target.started
        || state.shm == nullptr
        || state.copyManager == nullptr
        || (target.wantCursor && state.pointer == nullptr)) {
      return;
    }
    if (target.wantedWindow.empty()) {
      if (target.wantCaptureScale || target.output == nullptr || state.sourceManager == nullptr) {
        return;
      }
      if (target.region) {
        if (state.regionManager == nullptr) {
          return;
        }
        const auto& [x, y, width, height] = *target.region;
        target.source = umbriel_output_region_capture_manager_v1_create_source(
            state.regionManager, target.output, x, y, width, height
        );
      } else {
        target.source = ext_output_image_capture_source_manager_v1_create_source(state.sourceManager, target.output);
      }
    } else {
      if (target.toplevel == nullptr || state.windowSourceManager == nullptr) {
        return;
      }
      if (target.wantCaptureScale && target.captureScale == nullptr) {
        if (state.captureScaleManager == nullptr) {
          return;
        }
        target.captureScale = umbriel_capture_scale_manager_v1_get_toplevel_scale(
            state.captureScaleManager, target.toplevel, wl_fixed_from_double(target.captureScaleFactor)
        );
        umbriel_capture_scale_v1_add_listener(target.captureScale, &kCaptureScaleListener, &target);
      }
      target.source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
          state.windowSourceManager, target.toplevel
      );
    }
    target.started = true;
    target.session = ext_image_copy_capture_manager_v1_create_session(state.copyManager, target.source, 0);
    ext_image_copy_capture_session_v1_add_listener(target.session, &kSessionListener, &target);
    if (target.wantCursor) {
      ext_image_copy_capture_manager_v1_create_pointer_cursor_session(state.copyManager, target.source, state.pointer);
    }
    printTarget(target, "started");
  }

  void toplevelClosed(void*, ext_foreign_toplevel_handle_v1*) {}
  void toplevelDone(void*, ext_foreign_toplevel_handle_v1*) {}
  void toplevelTitle(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  void toplevelAppId(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  void toplevelIdentifier(void*, ext_foreign_toplevel_handle_v1* handle, const char* identifier) {
    if (state.primary.wantedWindow == identifier) {
      state.primary.toplevel = handle;
      state.primary.label = std::string("window:") + identifier;
    }
  }
  constexpr ext_foreign_toplevel_handle_v1_listener kToplevelListener = {
      .closed = toplevelClosed,
      .done = toplevelDone,
      .title = toplevelTitle,
      .app_id = toplevelAppId,
      .identifier = toplevelIdentifier,
  };
  void listToplevel(void*, ext_foreign_toplevel_list_v1*, ext_foreign_toplevel_handle_v1* handle) {
    ext_foreign_toplevel_handle_v1_add_listener(handle, &kToplevelListener, nullptr);
  }
  void listFinished(void*, ext_foreign_toplevel_list_v1*) {}
  constexpr ext_foreign_toplevel_list_v1_listener kToplevelListListener = {
      .toplevel = listToplevel,
      .finished = listFinished,
  };
  void registryGlobal(void*, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    const std::string_view iface(interface);
    if (iface == wl_shm_interface.name) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (iface == wl_seat_interface.name) {
      auto* seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
      wl_seat_add_listener(seat, &kSeatListener, nullptr);
    } else if (iface == zwp_linux_dmabuf_v1_interface.name) {
      state.dmabuf = static_cast<zwp_linux_dmabuf_v1*>(
          wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, std::min(version, 4U))
      );
    } else if (iface == wl_output_interface.name) {
      // v4 for the name event, so a two-output check can pick its own output.
      auto* output =
          static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4U)));
      wl_output_add_listener(output, &kOutputListener, nullptr);
    } else if (iface == ext_output_image_capture_source_manager_v1_interface.name) {
      state.sourceManager = static_cast<ext_output_image_capture_source_manager_v1*>(
          wl_registry_bind(registry, name, &ext_output_image_capture_source_manager_v1_interface, 1)
      );
    } else if (iface == ext_image_copy_capture_manager_v1_interface.name) {
      state.copyManager = static_cast<ext_image_copy_capture_manager_v1*>(
          wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1)
      );
    } else if (iface == umbriel_output_region_capture_manager_v1_interface.name) {
      state.regionManager = static_cast<umbriel_output_region_capture_manager_v1*>(
          wl_registry_bind(registry, name, &umbriel_output_region_capture_manager_v1_interface, 1)
      );
    } else if (iface == umbriel_capture_scale_manager_v1_interface.name) {
      state.captureScaleManager = static_cast<umbriel_capture_scale_manager_v1*>(
          wl_registry_bind(registry, name, &umbriel_capture_scale_manager_v1_interface, 1)
      );
    } else if (iface == ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) {
      state.windowSourceManager = static_cast<ext_foreign_toplevel_image_capture_source_manager_v1*>(
          wl_registry_bind(registry, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1)
      );
    } else if (iface == ext_foreign_toplevel_list_v1_interface.name) {
      auto* list = static_cast<ext_foreign_toplevel_list_v1*>(
          wl_registry_bind(registry, name, &ext_foreign_toplevel_list_v1_interface, 1)
      );
      ext_foreign_toplevel_list_v1_add_listener(list, &kToplevelListListener, nullptr);
    }
  }
  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryGlobalRemove};

  bool readCommands(std::string& commands) {
    char buffer[1024];
    const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count <= 0) {
      return count < 0 && (errno == EINTR || errno == EAGAIN);
    }
    commands.append(buffer, static_cast<size_t>(count));
    size_t newline = 0;
    while ((newline = commands.find('\n')) != std::string::npos) {
      std::istringstream command(commands.substr(0, newline));
      commands.erase(0, newline + 1);
      std::string action;
      std::string label;
      command >> action >> label;
      if (action == "protocol-test") {
        Target& target = state.primary;
        if (state.captureScaleManager == nullptr || target.toplevel == nullptr) {
          printLine("protocol-test-failed");
          return false;
        }
        if (label == "scale-negative" || label == "scale-over" || label == "scale-after-close") {
          if (target.captureScale == nullptr) {
            printLine("protocol-test-failed");
            return false;
          }
          const double factor = label == "scale-negative" ? -0.5 : label == "scale-over" ? 1.5 : 0.5;
          umbriel_capture_scale_v1_set_scale(target.captureScale, wl_fixed_from_double(factor));
        } else {
          ext_foreign_toplevel_handle_v1* toplevel = target.toplevel;
          wl_fixed_t factor = wl_fixed_from_int(1);
          if (label == "wrong-object") {
            // Deliberately send an object of the wrong type to test Wayland validation.
            toplevel = reinterpret_cast<ext_foreign_toplevel_handle_v1*>(state.shm);
          } else if (label == "missing-object") {
            toplevel = nullptr;
          } else if (label == "initial-negative" || label == "initial-over") {
            factor = wl_fixed_from_double(label == "initial-negative" ? -0.5 : 1.5);
          } else if (label != "create") {
            printLine("protocol-test-failed");
            return false;
          }
          umbriel_capture_scale_manager_v1_get_toplevel_scale(state.captureScaleManager, toplevel, factor);
        }
        const int roundtrip = wl_display_roundtrip(state.display);
        const int displayError = wl_display_get_error(state.display);
        if (roundtrip >= 0 || (displayError != EPROTO && displayError != EINVAL)) {
          std::println("protocol-test-failed {}", wl_display_get_error(state.display));
          std::fflush(stdout);
          return false;
        }
        const wl_interface* interface = nullptr;
        uint32_t id = 0;
        const uint32_t code = wl_display_get_protocol_error(state.display, &interface, &id);
        if (interface == nullptr && displayError == EINVAL) {
          printLine("marshal-error invalid-argument");
          return false;
        }
        std::println("protocol-error {} {}", interface != nullptr ? interface->name : "none", code);
        std::fflush(stdout);
        return false;
      }
      if (action == "destroy-scale") {
        Target& target = state.primary;
        if (target.captureScale == nullptr) {
          printLine("capture-control-failed");
          return false;
        }
        umbriel_capture_scale_v1_destroy(target.captureScale);
        target.captureScale = nullptr;
        target.wantCaptureScale = false;
        if (wl_display_roundtrip(state.display) < 0) {
          printLine("capture-control-failed");
          return false;
        }
        printLine("scale-destroyed");
        continue;
      }
      if (action == "pause" || action == "release") {
        Target& target = state.primary;
        if (target.frame != nullptr) {
          ext_image_copy_capture_frame_v1_destroy(target.frame);
          target.frame = nullptr;
        }
        if (target.session != nullptr) {
          ext_image_copy_capture_session_v1_destroy(target.session);
          target.session = nullptr;
        }
        if (action == "release" && target.source != nullptr) {
          ext_image_capture_source_v1_destroy(target.source);
          target.source = nullptr;
          target.started = false;
        }
        target.announced = false;
        target.stopped = false;
        if (wl_display_roundtrip(state.display) < 0) {
          printLine("capture-control-failed");
          return false;
        }
        printLine(action == "pause" ? "capture-paused" : "capture-released");
        continue;
      }
      if (action == "resume") {
        Target& target = state.primary;
        if (target.session != nullptr) {
          printLine("capture-control-failed");
          return false;
        }
        if (target.source == nullptr) {
          startCapture(target);
        } else {
          target.session = ext_image_copy_capture_manager_v1_create_session(state.copyManager, target.source, 0);
          ext_image_copy_capture_session_v1_add_listener(target.session, &kSessionListener, &target);
        }
        if (target.session == nullptr || wl_display_roundtrip(state.display) < 0) {
          printLine("capture-control-failed");
          return false;
        }
        printLine("capture-resumed");
        continue;
      }
      if (action == "scale") {
        const std::string& factorText = label;
        char* end = nullptr;
        const double factor = std::strtod(factorText.c_str(), &end);
        if (factorText.empty()
            || end != factorText.c_str() + factorText.size()
            || !std::isfinite(factor)
            || factor < 0.0
            || factor > 1.0
            || state.primary.captureScale == nullptr) {
          printLine("scale-failed");
          return false;
        }
        umbriel_capture_scale_v1_set_scale(state.primary.captureScale, wl_fixed_from_double(factor));
        if (wl_display_roundtrip(state.display) < 0) {
          printLine("scale-failed");
          return false;
        }
        printLine("scale-set");
        continue;
      }
      if (action != "sync" || label.empty() || wl_display_roundtrip(state.display) < 0) {
        printLine("sync-failed");
        return false;
      }
      std::println("synced {} {} {}", label, state.primary.label, state.primary.frames);
      if (pixelWanted()) {
        std::println("synced {} {} {}", label, state.pixel.label, state.pixel.frames);
      }
      std::fflush(stdout);
    }
    return true;
  }
} // namespace

int main(int argc, char** argv) {
  if (const char* probes = std::getenv("CAPTURE_PROBES")) {
    std::istringstream input(probes);
    int x = 0, y = 0;
    while (input >> x) {
      if (!(input >> y) || x < 0 || y < 0) {
        printLine("invalid CAPTURE_PROBES: expected nonnegative x y pairs");
        return 2;
      }
      state.probes.push_back({static_cast<uint32_t>(x), static_cast<uint32_t>(y)});
    }
    if (!input.eof() || state.probes.empty()) {
      printLine("invalid CAPTURE_PROBES: expected nonnegative x y pairs");
      return 2;
    }
  }
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--cursor") {
      state.primary.wantCursor = true;
    } else if (arg == "--dmabuf") {
      state.primary.wantDmabuf = true;
    } else if (arg == "--output" && i + 1 < argc) {
      state.primary.wantedOutput = argv[++i];
    } else if (arg == "--pixel-output" && i + 1 < argc) {
      state.pixel.wantedOutput = argv[++i];
    } else if (arg == "--window" && i + 1 < argc) {
      state.primary.wantedWindow = argv[++i];
    } else if (arg == "--region" && i + 1 < argc) {
      const std::string_view text(argv[++i]);
      std::array<int32_t, 4> box{};
      const char* cursor = text.data();
      const char* const end = text.data() + text.size();
      bool valid = true;
      for (std::size_t field = 0; field < box.size() && valid; ++field) {
        const auto [next, error] = std::from_chars(cursor, end, box[field]);
        const bool last = field + 1 == box.size();
        valid = error == std::errc{} && (last ? next == end : next != end && *next == ',');
        cursor = next + 1;
      }
      if (!valid) {
        printLine("invalid region: expected X,Y,W,H");
        return 2;
      }
      state.primary.region = box;
    } else if (arg == "--capture-scale" && i + 1 < argc) {
      const std::string factorText(argv[++i]);
      char* end = nullptr;
      const double factor = std::strtod(factorText.c_str(), &end);
      if (factorText.empty()
          || end != factorText.c_str() + factorText.size()
          || !std::isfinite(factor)
          || factor < 0.0
          || factor > 1.0) {
        printLine("invalid capture scale: expected a factor in [0, 1]");
        return 2;
      }
      state.primary.wantCaptureScale = true;
      state.primary.captureScaleFactor = factor;
    } else {
      printLine(
          "usage: capture-client [--cursor] [--dmabuf] [--output NAME | --window ID] [--pixel-output NAME] "
          "[--capture-scale FACTOR] [--region X,Y,W,H]"
      );
      return 2;
    }
  }
  if (state.primary.region && !state.primary.wantedWindow.empty()) {
    printLine("--region captures an output, not a window");
    return 2;
  }
  if (state.primary.wantCaptureScale && state.primary.wantedWindow.empty()) {
    printLine("--capture-scale requires --window");
    return 2;
  }
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    printLine("connect-failed");
    return 1;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, nullptr);
  const bool deferStart = std::getenv("CAPTURE_DEFER_START") != nullptr;
  for (int i = 0; i < 4; ++i) {
    if (wl_display_roundtrip(state.display) < 0) {
      printLine("start-failed");
      return 1;
    }
    if (deferStart) {
      if (state.primary.toplevel != nullptr && state.captureScaleManager != nullptr) {
        break;
      }
      continue;
    }
    startCapture(state.primary);
    if (pixelWanted()) {
      startCapture(state.pixel);
    }
    if (state.primary.started && (!pixelWanted() || state.pixel.started)) {
      break;
    }
  }
  if (deferStart && state.primary.toplevel != nullptr && state.captureScaleManager != nullptr) {
    printLine("protocol-test-ready");
  } else if (deferStart || !state.primary.started || (pixelWanted() && !state.pixel.started)) {
    printLine("start-failed");
    return 1;
  }
  const bool control = std::getenv("CAPTURE_CONTROL") != nullptr;
  std::string commands;
  while (wl_display_dispatch_pending(state.display) >= 0) {
    if (wl_display_flush(state.display) < 0 && errno != EAGAIN) {
      break;
    }
    pollfd sources[] = {
        {.fd = wl_display_get_fd(state.display), .events = POLLIN, .revents = 0},
        {.fd = control ? STDIN_FILENO : -1, .events = POLLIN, .revents = 0},
    };
    if (poll(sources, 2, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if ((sources[0].revents & (POLLERR | POLLHUP)) != 0
        || ((sources[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0)) {
      break;
    }
    if ((sources[1].revents & (POLLIN | POLLHUP)) != 0 && !readCommands(commands)) {
      break;
    }
  }
  return 1;
}
