#pragma once

struct wlr_xdg_toplevel;

namespace umbriel {

  class Server;
  class View;

  // Helpers shared by the Server implementation files.
  namespace server_detail {
    View* viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel);
  } // namespace server_detail

} // namespace umbriel
