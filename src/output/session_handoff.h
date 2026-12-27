#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

struct wl_event_loop;
struct wlr_box;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_output;
struct wlr_render_pass;
struct wlr_renderer;
struct wlr_texture;

namespace umbriel {
  struct StartupFrame {
    wlr_scene_node* node = nullptr;
    // The scene can release the source buffer after uploading its texture.
    int imageWidth = 0;
    int imageHeight = 0;

    void place(const wlr_box& box) const;
  };

  // A login manager supplies only public, opaque pixels. No session surfaces cross this connection.
  class SessionHandoff {
  public:
    SessionHandoff() = default;
    ~SessionHandoff();
    SessionHandoff(const SessionHandoff&) = delete;
    SessionHandoff& operator=(const SessionHandoff&) = delete;

    bool connected() const { return m_socket >= 0; }
    void connectManager();
    void ready();
    void prepareExit();
    void retire(wl_event_loop* loop);
    StartupFrame startupFrame(wlr_scene_tree* tree, std::string_view connector) const;
    wlr_texture* exitFrame(wlr_renderer* renderer, std::string_view connector) const;
    static void draw(wlr_render_pass* pass, wlr_texture* texture, wlr_output& output);

  private:
    void reset();
    void receiveFrame();
    int m_socket = -1;
    void* m_data = nullptr;
    std::size_t m_size = 0;
  };
} // namespace umbriel
