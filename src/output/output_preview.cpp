#include "output/output_preview.h"

#include "config/overrides.h"
#include "config/store.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "output/output.h"
#include "output/output_topology.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <ranges>
#include <utility>
#include <wayland-server-core.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("output-preview");
    constexpr int kTimeoutMs = 15000;
    constexpr const char* kRestoreFailed = "failed to restore the previous output layout";
    using Clock = std::chrono::steady_clock;

    bool displayKey(const OutputTopology& topology, std::span<const std::string> key) {
      static constexpr std::string_view fields[] = {
          "enabled", "mode",           "position",         "scale",         "transform",         "vrr",
          "hdr",     "sdr_white",      "sdr_transfer",     "color_profile", "sdr_gamut",         "bit_depth",
          "tearing", "direct_scanout", "focus_at_startup", "screen_effect", "screen_cast_effect"
      };
      return key.size() == 3
          && key.front() == "output"
          && std::ranges::contains(fields, key.back())
          && std::ranges::any_of(topology.all(), [&](const auto& output) {
               return outputNameMatch(output->identity(), key[1]) != OutputNameMatch::None;
             });
    }
  } // namespace

  struct OutputPreview::Pending {
    uint64_t id = 0;
    toml::table overrides;
    wl_event_source* timer = nullptr;
    Clock::time_point deadline;

    ~Pending() {
      if (timer != nullptr) {
        wl_event_source_remove(timer);
      }
    }
  };

  OutputPreview::OutputPreview(const OutputTopology& topology, Hooks hooks)
      : m_topology(topology), m_hooks(std::move(hooks)) {}
  OutputPreview::~OutputPreview() = default;

  uint64_t OutputPreview::activeId() const { return active() ? m_pending->id : 0; }

  std::expected<OutputPreview::Started, std::string> OutputPreview::start(const nlohmann::json& changes) {
    if (active()) {
      return std::unexpected("an output preview is already active");
    }
    auto& store = configStore();
    if (store.overrides().contains("output")) {
      return std::unexpected("clear runtime output overrides before previewing");
    }
    auto next = configoverrides::batch(store.persistedOverrides(), changes, [this](auto key) {
      return displayKey(m_topology, key);
    });
    if (!next) {
      return std::unexpected(next.error());
    }
    if (*next == store.persistedOverrides()) {
      return std::unexpected("no output changes to preview");
    }
    Config candidate;
    std::string error;
    if (!store.previewOutputs(*next, candidate, error)) {
      return std::unexpected(error);
    }
    m_pending = std::make_unique<Pending>();
    m_pending->overrides = std::move(*next);
    wl_event_loop* loop = nullptr;
    for (const auto& output : m_topology.all()) {
      output->stagePreview(candidate);
      if (output->settings().enabled() && !output->dpmsOff()) {
        loop = output->wlr()->event_loop;
      }
    }
    if (loop == nullptr) {
      clear();
      return std::unexpected("at least one display must remain on");
    }
    m_pending->timer = wl_event_loop_add_timer(loop, onTimeout, this);
    if (m_pending->timer == nullptr) {
      clear();
      return std::unexpected("cannot create an output preview timer");
    }
    if (!m_hooks.apply() || std::ranges::none_of(m_topology.all(), [](const auto& output) {
          return output->desktopEnabled() && output->wlr()->enabled;
        })) {
      return std::unexpected(cancel() ? "failed to apply the output preview" : kRestoreFailed);
    }
    m_pending->deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
    if (wl_event_source_timer_update(m_pending->timer, kTimeoutMs) < 0) {
      return std::unexpected(cancel() ? "cannot start the output preview timer" : kRestoreFailed);
    }
    m_pending->id = ++m_nextId;
    return Started{.id = m_pending->id, .timeoutMs = kTimeoutMs};
  }

  OutputPreview::Result OutputPreview::find(uint64_t id) const {
    if (id != 0 && id == m_failedRestoreId) {
      return std::unexpected(kRestoreFailed);
    }
    if (id == 0 || id != activeId()) {
      return std::unexpected("unknown output preview");
    }
    return {};
  }

  OutputPreview::Result OutputPreview::revert(uint64_t id) {
    if (const Result known = find(id); !known) {
      return known;
    }
    if (!cancel()) {
      return std::unexpected(kRestoreFailed);
    }
    return {};
  }

  OutputPreview::Result OutputPreview::confirm(uint64_t id) {
    if (const Result known = find(id); !known) {
      return known;
    }
    // A confirm request and the timer can be ready on the same event loop dispatch.
    if (Clock::now() >= m_pending->deadline) {
      return std::unexpected(cancel() ? "output preview expired" : kRestoreFailed);
    }
    std::string error;
    const auto result = configStore().confirmOutputs(std::move(m_pending->overrides), error);
    if (!result.success) {
      return std::unexpected(cancel() ? error : kRestoreFailed);
    }
    clear();
    m_hooks.accept(result);
    return {};
  }

  void OutputPreview::clear() {
    for (const auto& output : m_topology.all()) {
      output->finishPreview();
    }
    m_pending.reset();
  }

  void OutputPreview::abandon() { m_pending.reset(); }

  bool OutputPreview::cancel() {
    if (!active()) {
      return true;
    }
    for (const auto& output : m_topology.all()) {
      output->stageRollback();
    }
    const bool restored = m_hooks.apply();
    if (!restored) {
      // The timer can run before the client asks to revert. Preserve a failed
      // rollback for that ID without holding the next preview open.
      if (m_pending->id != 0) {
        m_failedRestoreId = m_pending->id;
      }
      kLog.error("failed to restore the previous display configuration");
    }
    clear();
    return restored;
  }

  int OutputPreview::onTimeout(void* data) {
    static_cast<OutputPreview*>(data)->cancel();
    return 0;
  }
} // namespace umbriel
