#pragma once

struct wl_display;
struct wl_global;

namespace umbriel {
  class View;

  class ToplevelIconProtocol {
  public:
    explicit ToplevelIconProtocol(wl_display* display);
    ~ToplevelIconProtocol();

    ToplevelIconProtocol(const ToplevelIconProtocol&) = delete;
    ToplevelIconProtocol& operator=(const ToplevelIconProtocol&) = delete;

    // Sends updated icon metadata (name, buffer_info, done) to every active observer of `view`.
    void notifyViewIconChanged(const View& view);

    struct State;

  private:
    wl_global* m_global = nullptr;
    State* m_state = nullptr;
  };
} // namespace umbriel
