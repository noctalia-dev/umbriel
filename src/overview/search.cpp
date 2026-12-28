#include "overview/search.h"

#include "input/event_time.h"
#include "umbriel-overview-search-v1-server-protocol.h"

#include <glib.h>
#include <stdexcept>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {

  OverviewSearch::OverviewSearch(wl_display* display, wl_signal& keyboardFocus)
      : m_global(wl_global_create(display, &umbriel_overview_search_v1_interface, 1, this, bind)) {
    if (!m_global) {
      throw std::runtime_error("failed to create overview search global");
    }
    m_keyboardFocus.notify = onKeyboardFocus;
    wl_signal_add(&keyboardFocus, &m_keyboardFocus);
  }

  OverviewSearch::~OverviewSearch() {
    wl_list_remove(&m_keyboardFocus.link);
    if (m_shell) {
      wl_resource_destroy(m_shell);
    }
    wl_global_destroy(m_global);
  }

  void OverviewSearch::onKeyboardFocus(wl_listener* listener, void* /*data*/) {
    OverviewSearch* self;
    self = wl_container_of(listener, self, m_keyboardFocus);
    self->reset();
  }

  void OverviewSearch::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_overview_search_v1_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .set_enabled =
            [](wl_client*, wl_resource* resource, uint32_t enabled) {
              if (auto* search = static_cast<OverviewSearch*>(wl_resource_get_user_data(resource))) {
                search->m_enabled = enabled == 1;
                if (!search->m_enabled) {
                  search->reset();
                }
              }
            },
    };
    auto* resource = wl_resource_create(client, &umbriel_overview_search_v1_interface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto& self = *static_cast<OverviewSearch*>(data);
    uid_t uid{};
    wl_client_get_credentials(client, nullptr, &uid, nullptr);
    if (self.m_shell || uid != getuid()) {
      wl_resource_set_implementation(resource, &impl, nullptr, nullptr);
      umbriel_overview_search_v1_send_unavailable(resource);
      return;
    }
    self.m_shell = resource;
    wl_resource_set_implementation(resource, &impl, data, [](wl_resource* target) {
      auto& search = *static_cast<OverviewSearch*>(wl_resource_get_user_data(target));
      search.reset();
      search.m_enabled = false;
      search.m_shell = nullptr;
    });
  }

  bool OverviewSearch::start(uint32_t keysym) {
    if (!m_enabled || !g_unichar_isalnum(xkb_keysym_to_utf32(keysym))) {
      return false;
    }
    char text[8];
    if (xkb_keysym_to_utf8(keysym, text, sizeof(text)) <= 0) {
      return false;
    }
    m_started = monotonicMsec();
    umbriel_overview_search_v1_send_start(m_shell, text);
    return true;
  }

  bool OverviewSearch::continueSearch(uint32_t keysym, bool shift) {
    if (!m_started) {
      return false;
    }
    // A shell that fails to map its panel must not strand overview navigation.
    if (monotonicMsec() - *m_started >= 1000) {
      reset();
      return false;
    }
    umbriel_overview_search_v1_send_key(m_shell, keysym, shift);
    return true;
  }

} // namespace umbriel
