#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

struct wl_event_loop;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_output;
struct wlr_render_pass;
struct wlr_renderer;
struct wlr_texture;

namespace umbriel {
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
    wlr_scene_buffer* startupFrame(wlr_scene_tree* tree, std::string_view connector) const;
    static void resize(wlr_scene_buffer* node, int width, int height);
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
