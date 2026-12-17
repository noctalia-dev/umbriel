#include "output/scanout_surface.h"

#include "check.h"
#include "wlr.h"

#include <initializer_list>

using umbriel::ScanoutSurface;

namespace {

  struct Surface {
    wlr_surface value{};

    Surface() {
      wl_signal_init(&value.events.destroy);
      wl_signal_init(&value.events.unmap);
      wl_list_init(&value.current_outputs);
    }
  };

  struct Display {
    wlr_output output{};
    wlr_surface_output membership{};

    explicit Display(Surface& surface) {
      wl_signal_init(&output.events.commit);
      wl_signal_init(&output.events.destroy);
      output.enabled = true;
      membership.output = &output;
      membership.surface = &surface.value;
      wl_list_insert(&surface.value.current_outputs, &membership.link);
    }

    void commit(uint32_t fields) {
      wlr_output_state state{};
      state.committed = fields;
      wlr_output_event_commit event{};
      event.output = &output;
      event.state = &state;
      wl_signal_emit_mutable(&output.events.commit, &event);
    }
  };

} // namespace

UMBRIEL_TEST(onlyAcceptedScanoutOnALiveOutputPipelines) {
  Surface surface;
  Display left(surface);
  Display right(surface);
  ScanoutSurface first(&left.output);
  ScanoutSurface second(&right.output);
  ScanoutSurface candidate;
  candidate.set(&surface.value);
  CHECK(!ScanoutSurface::active(&surface.value));
  first.set(candidate.surface());
  CHECK(!ScanoutSurface::active(&surface.value));
  second.set(candidate.surface());
  left.commit(WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED);
  CHECK(ScanoutSurface::active(&surface.value));
  left.commit(WLR_OUTPUT_STATE_BUFFER);
  CHECK(!ScanoutSurface::active(&surface.value));
  left.output.enabled = false;
  CHECK(ScanoutSurface::active(&surface.value));
  right.output.enabled = false;
  right.commit(WLR_OUTPUT_STATE_ENABLED);
  right.output.enabled = true;
  CHECK(!ScanoutSurface::active(&surface.value));
  second.set(candidate.surface());
  CHECK(ScanoutSurface::active(&surface.value));
  wl_signal_emit_mutable(&right.output.events.destroy, &right.output);
  CHECK(!ScanoutSurface::active(&surface.value));
}

UMBRIEL_TEST(unknownRenderersCannotOptIntoImplicitFencePipelining) {
  wlr_renderer other{};
  CHECK(fx_renderer_ignores_implicit_fences(nullptr));
  CHECK(fx_renderer_ignores_implicit_fences(&other));
}

UMBRIEL_TEST(unmapAndDestructionInvalidateBothStagedAndCommittedSurfaces) {
  Surface surface;
  Display display(surface);
  ScanoutSurface owner(&display.output);
  ScanoutSurface candidate;
  for (wl_signal* signal : {&surface.value.events.unmap, &surface.value.events.destroy}) {
    owner.set(&surface.value);
    candidate.set(&surface.value);
    wl_signal_emit_mutable(signal, &surface.value);
    CHECK(candidate.surface() == nullptr);
    CHECK(owner.surface() == nullptr);
    CHECK(!ScanoutSurface::active(&surface.value));
    CHECK(wl_list_empty(&surface.value.events.destroy.listener_list));
    CHECK(wl_list_empty(&surface.value.events.unmap.listener_list));
  }
}

int main() { return RUN_TESTS(); }
