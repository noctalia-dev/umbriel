#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

struct wl_resource;
struct wl_client;
struct wlr_box;
namespace umbriel {
  enum class RegionModifier : uint32_t;
  class Screenshots;
  class Server;
  class View;

  class ScreenshotProtocol {
  public:
    enum class Mode : uint8_t { Image, PickOutput, Outputs, PickColor };
    enum class Action : uint32_t { Default, Copy, Save };
    struct Frame {
      std::string output;
      int width, height;
    };

    struct RegionOptions {
      RegionModifier modifier;
      float borderWidth;
      float dimOpacity;
      bool showHint;
      bool showDimensions;
    };

    struct Request {
      Mode mode;
      View* window;
      bool confirm;
      bool freeze;
      int32_t x, y, width, height;
      std::optional<RegionOptions> region;
    };

    struct Pointer {
      int fd = -1;
      uint32_t frame = 0;
      int x = 0, y = 0, width = 0, height = 0;
    };

    void initialize(Server& server, Screenshots& owner);
    static bool visible(Server& server, const wl_client* client);
    void region(const wlr_box& box) const;
    void image(int fd, std::span<const Frame> frames, const Pointer& cursor, Action action);
    void color(uint32_t rgb);
    void cancelled();
    void failed();

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void request(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output,
        wl_resource* toplevel, uint32_t confirm, uint32_t freeze, int32_t x, int32_t y, int32_t width, int32_t height,
        std::optional<RegionOptions> region = {}
    );
    static void disconnect(wl_resource* resource);
    Screenshots* m_owner = nullptr;
    Server* m_server = nullptr;
    wl_resource* m_requester = nullptr;
    uint32_t m_serial = 0;
  };
} // namespace umbriel
