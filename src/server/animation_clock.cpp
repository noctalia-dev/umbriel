#include "server/animation_clock.h"

#include "core/animation.h"
#include "core/tracy.h"
#include "output/output.h"
#include "server/server.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <ctime>

namespace umbriel {

  namespace {
    uint64_t monotonicClockMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }
  } // namespace

  void AnimationClock::add(Animatable* animatable) {
    if (animatable == nullptr) {
      return;
    }
    // Insert after every owner in an earlier or equal phase, so the registry
    // stays in phase order and registration order is preserved within a phase.
    const auto phase = animatable->animationPhase();
    const auto at =
        std::ranges::find_if(m_owners, [phase](const Animatable* entry) { return entry->animationPhase() > phase; });
    m_owners.insert(at, animatable);
  }

  void AnimationClock::remove(Animatable* animatable) { std::erase(m_owners, animatable); }

  bool AnimationClock::tick(double nowMsec) {
    UMBRIEL_ZONE("AnimationClock::tick");
    // Outputs tick at their own vblank instants, which interleave. Animation state is shared, so an earlier instant
    // than the last tick never moves it backwards.
    if (nowMsec <= m_lastTickMsec) {
      return active();
    }
    m_lastTickMsec = nowMsec;

    bool active = false;
    // Iterate a copy so a registration during the pass cannot invalidate the walk. Nothing unregisters mid-pass:
    // snapshots are reaped below rather than from their own tick, and no owner destroys another. The phase order is
    // what makes that hold, since finishing the overview calls focusView, which reorders the view registry after every
    // view has already ticked.
    m_scratch.assign(m_owners.begin(), m_owners.end());
    for (Animatable* owner : m_scratch) {
      active = owner->tickAnimations(nowMsec) || active;
    }

    m_server.closeSnapshots().reap();
    return active;
  }

  bool AnimationClock::active() const {
    return std::ranges::any_of(m_owners, [](const Animatable* owner) { return owner->hasActiveAnimations(); });
  }

  bool AnimationClock::activeFor(const Output* output) const {
    if (output == nullptr) {
      return false;
    }
    return std::ranges::any_of(m_owners, [output](const Animatable* owner) {
      return owner->hasActiveAnimations() && owner->animatesOn(output);
    });
  }

  uint64_t AnimationClock::nowMsec() const {
    return static_cast<uint64_t>(frameMsec(static_cast<double>(monotonicClockMsec())));
  }

  double AnimationClock::frameMsec(double monotonicMsec) const {
#ifdef UMBRIEL_HARNESS
    if (m_frozenMsec) {
      return static_cast<double>(*m_frozenMsec);
    }
    return monotonicMsec + static_cast<double>(m_offsetMsec);
#else
    return monotonicMsec;
#endif
  }

#ifdef UMBRIEL_HARNESS
  void AnimationClock::freeze() {
    if (!m_frozenMsec) {
      m_frozenMsec = nowMsec();
    }
    // The frozen instant may equal the last tick's; ticking it once more lets views re-sync their effects'
    // clockAdvancing on the next frame instead of skipping it as a repeat.
    m_lastTickMsec = 0;
    for (const auto& output : m_server.outputs().all()) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  bool AnimationClock::advance(uint64_t ms) {
    if (!m_frozenMsec) {
      return false;
    }
    // An action taken while frozen may have left its arrange for the next frame; run it now so the motion it starts
    // belongs to this instant. Every frame since the freeze ticked the same instant, which the tick skips as a repeat,
    // so an animation that began meanwhile has no start time yet. Tick once more at that instant to give it one.
    for (const auto& output : m_server.outputs().all()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->flushArrange();
      }
    }
    m_lastTickMsec = 0;
    tick(static_cast<double>(*m_frozenMsec));
    *m_frozenMsec += ms;
    for (const auto& output : m_server.outputs().all()) {
      wlr_output_schedule_frame(output->wlr());
    }
    return true;
  }

  void AnimationClock::resume() {
    if (m_frozenMsec) {
      m_offsetMsec = static_cast<int64_t>(*m_frozenMsec) - static_cast<int64_t>(monotonicClockMsec());
      m_frozenMsec.reset();
    }
    for (const auto& output : m_server.outputs().all()) {
      wlr_output_schedule_frame(output->wlr());
    }
  }
#endif

} // namespace umbriel
