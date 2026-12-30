#pragma once

struct wl_event_source;

namespace umbriel {

  class Server;
  class View;

  // Keeps clients no output draws going: tells them once they are suspended, and sends frame callbacks to those that
  // still have to draw.
  class ClientFrames {
  public:
    explicit ClientFrames(Server& server) : m_server(server) {}

    ClientFrames(const ClientFrames&) = delete;
    ClientFrames& operator=(const ClientFrames&) = delete;

    void start();
    void stop();

    // Re-derive every toplevel's suspended state once the current dispatch settles, so a transition that hides and
    // shows a window within one dispatch never reaches the client.
    void scheduleSuspensionSync();
    // Start the hidden windows' tick after a change that can leave a window waiting on it. It stops by itself once no
    // window does.
    void arm();
    // True while `view`'s client must keep drawing although its frame is hidden: an overview card or a toplevel capture
    // draws its content off the shared scene, or a `background_render` rule asks for it.
    bool rendersOffscreen(const View& view) const;

  private:
    static int onHiddenTimer(void* data);
    static int onUndrawnTimer(void* data);
    static void onSuspensionSyncIdle(void* data);
    // Send due callbacks and arm the shared timer for the earliest remaining deadline.
    void dispatchBackgroundRender();

    Server& m_server;
    wl_event_source* m_hiddenTimer = nullptr;
    bool m_hiddenArmed = false;
    // Paces `background_render` windows no output draws at their output's refresh rate; disarmed while there is none.
    wl_event_source* m_undrawnTimer = nullptr;
    wl_event_source* m_suspensionIdle = nullptr;
  };

} // namespace umbriel
