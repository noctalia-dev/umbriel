#pragma once

struct wl_global;
struct wlr_ext_image_capture_source_v1;
struct wlr_output;

namespace umbriel {
  class Server;

  // umbriel-output-region-capture-v1: image capture sources that copy a fixed rectangle of an output.
  class OutputRegionCaptureProtocol {
  public:
    explicit OutputRegionCaptureProtocol(Server& server);
    ~OutputRegionCaptureProtocol();

    OutputRegionCaptureProtocol(const OutputRegionCaptureProtocol&) = delete;
    OutputRegionCaptureProtocol& operator=(const OutputRegionCaptureProtocol&) = delete;

    // The output a region source copies from, or null when the source is not a region source.
    static wlr_output* outputFromSource(wlr_ext_image_capture_source_v1* source);

  private:
    wl_global* m_global = nullptr;
  };
} // namespace umbriel
