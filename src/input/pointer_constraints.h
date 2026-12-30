#pragma once

#include "core/session_context.h"
#include "input/input_targets.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_input_device;
struct wlr_pointer_constraint_v1;
struct wlr_pointer_constraints_v1;
struct wlr_surface;

namespace umbriel {

  class Cursor;
  class Seat;
  class View;

  // Whether both surfaces belong to the window that a constraint on either one holds, popups and X11 menus included.
  bool sameConstraintWindow(wlr_surface* a, wlr_surface* b);

  // What holds the pointer in place: the lock or confinement of the keyboard-focused window's client, and the window's
  // confine_pointer rule. Turns the motion of a locked pointer into relative motion for the client.
  class PointerConstraints {
  public:
    PointerConstraints(Cursor& cursor, SessionContext session, InputTargets targets, Seat& seat);
    ~PointerConstraints();

    PointerConstraints(const PointerConstraints&) = delete;
    PointerConstraints& operator=(const PointerConstraints&) = delete;

    const wlr_pointer_constraint_v1* active() const { return m_active; }
    void clear();
    // Activates the constraint of `surface`, which must have pointer focus, and drops any other.
    void update(wlr_surface* surface);
    // Drops a constraint whose window is gone from view, then tells whether the pointer is locked.
    bool refreshLock();
    // Whether the active constraint lets the pointer stand at this point of `surface`.
    bool allows(const wlr_surface* surface, double sx, double sy) const;
    // Shortens a layout motion to what a client's confinement allows. False when it allows none.
    bool confine(double* dx, double* dy) const;
    void confineToRule(double* dx, double* dy);
    // Layout box the focused window's confine_pointer rule holds the pointer in, while the pointer is in it.
    std::optional<wlr_box> ruleBounds() const;
    // True when `view` has the rule, or had it when the keyboard escaped it.
    bool ruleApplies(View& view) const;
    // The keyboard left `view`: its confinement stays off until the pointer re-enters.
    void releaseRule(View& view);

    // Motion of a device while the pointer is locked.
    void noteRelativeMotion();
    void lockedAbsoluteMotion(const wlr_input_device* device, uint32_t timeMsec, double lx, double ly);
    void forgetDevice(const wlr_input_device* device);
    void forgetDevices() { m_lockedMotion = {}; }

    // A screenshot selection borrows the cursor and returns it at the end, so even a one-shot lock survives it. False
    // without a constraint to keep.
    bool beginSelection();
    void selectionMotion(const wlr_input_device* device, double lx, double ly);
    void endSelection();

  private:
    struct PointerPosition {
      double x;
      double y;
      bool operator==(const PointerPosition&) const = default;
    };
    struct LockedMotion {
      std::unordered_map<const wlr_input_device*, PointerPosition> positions;
      std::optional<PointerPosition> hintBeforeRelative;
      std::optional<PointerPosition> selectionOrigin;
    };
    struct Watch {
      PointerConstraints* owner = nullptr;
      wlr_pointer_constraint_v1* constraint = nullptr;
      wl_listener setRegion{};
      wl_listener destroy{};
    };
    static void onNewConstraint(wl_listener* listener, void* data);
    static void onKeyboardFocusChange(wl_listener* listener, void* data);
    void add(wlr_pointer_constraint_v1* constraint);
    // A pointer constraint belongs to the keyboard-focused window; re-evaluate it
    // when that focus changes so a background game cannot trap the pointer.
    void refresh();
    static void onSetRegion(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    void handleDestroy(Watch* watch);
    void scheduleUpdate();
    static void onUpdateIdle(void* data);
    void setActive(wlr_pointer_constraint_v1* constraint);
    bool surfaceActive() const;
    bool warpIntoRegion(wlr_pointer_constraint_v1* constraint);
    std::optional<PointerPosition> hintPosition(const wlr_pointer_constraint_v1* constraint) const;
    void warpToHint(wlr_pointer_constraint_v1* constraint);
    bool ruleEligible(View& view) const;

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    Seat& m_seat;
    wlr_pointer_constraints_v1* m_manager;
    wl_listener m_newConstraint{};
    wl_listener m_keyboardFocusChange{};
    wlr_pointer_constraint_v1* m_active = nullptr;
    std::unordered_map<wlr_pointer_constraint_v1*, std::unique_ptr<Watch>> m_watches;
    LockedMotion m_lockedMotion;
    // A stable map ID preserves keyboard escape when a focus-sensitive rule stops matching, without retaining a
    // View pointer across unmap. Reloading config retires the escape so disabled rules cannot affect native input.
    std::string m_releasedRuleView;
    uint64_t m_releasedRuleGeneration = 0;
    wl_event_source* m_updateIdle = nullptr;
  };

} // namespace umbriel
