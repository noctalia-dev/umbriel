#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace umbriel {
  class Animatable;
  class Output;
  class Server;

  // The instant every animation runs from, and the owners advanced to it. Outputs drive it from their own vblanks.
  class AnimationClock {
  public:
    explicit AnimationClock(Server& server) : m_server(server) {}

    AnimationClock(const AnimationClock&) = delete;
    AnimationClock& operator=(const AnimationClock&) = delete;

    // The registry is kept in phase order, so the traversals below never re-state which owners exist or in what order
    // they run.
    void add(Animatable* animatable);
    void remove(Animatable* animatable);

    // Advances every owner once per msec and reports whether anything is still animating.
    bool tick(double nowMsec);
    bool active() const;
    bool activeFor(const Output* output) const;

    // Whole milliseconds, for timers and effect time. Follows the monotonic clock unless a test build froze it.
    uint64_t nowMsec() const;
    // Fractional milliseconds at a CLOCK_MONOTONIC instant such as an output's latest vblank. Frames tick from it, so
    // motion steps keep sub-millisecond spacing.
    double frameMsec(double monotonicMsec) const;
#ifdef UMBRIEL_HARNESS
    void freeze();
    // Moves a frozen clock forward and schedules a frame on every output. False when the clock is not frozen.
    bool advance(uint64_t ms);
    // Continues from the frozen time, so animation time never runs backwards.
    void resume();
    bool frozen() const { return m_frozenMsec.has_value(); }
#endif

  private:
    Server& m_server;
    std::vector<Animatable*> m_owners;
    std::vector<Animatable*> m_scratch;
    // The last tick's instant: an output's earlier one is skipped, and several outputs can tick per vblank.
    double m_lastTickMsec = 0;
#ifdef UMBRIEL_HARNESS
    std::optional<uint64_t> m_frozenMsec;
    int64_t m_offsetMsec = 0;
#endif
  };

} // namespace umbriel
