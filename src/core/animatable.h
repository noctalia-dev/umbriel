#pragma once

#include <cstdint>

namespace umbriel {

  class DesktopOutput;

  // Owners tick in phase order, and the order is load-bearing. Finishing an overview animation calls
  // FocusManager::focusView, which moves the focused view to the front of the view registry; views must therefore be
  // done with their pass before any overlay runs. Within a phase the order does not matter.
  enum class AnimationPhase : uint8_t {
    Views,
    Workspaces,
    Overlays,
  };

  // Anything the central frame tick advances. Registering with the AnimationClock is the only thing an owner has to do;
  // the three traversals (advance, is-anything-running, is-anything-running-for-this-output) all derive from this.
  class Animatable {
  public:
    Animatable() = default;
    virtual ~Animatable() = default;
    Animatable(const Animatable&) = delete;
    Animatable& operator=(const Animatable&) = delete;

    virtual AnimationPhase animationPhase() const = 0;
    // Advance to `nowMsec`; true while anything is still running.
    virtual bool tickAnimations(double nowMsec) = 0;
    virtual bool hasActiveAnimations() const = 0;
    // Whether `output` has to keep scheduling frames for this owner. An owner spanning every output (the overview)
    // answers true for all of them; one with no output yet answers false for all.
    virtual bool animatesOn(const DesktopOutput* output) const = 0;
  };

} // namespace umbriel
