#pragma once

#include "scene/capture_output.h"
#include "scene/region_overlay.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct wlr_cursor;
struct wlr_renderer;
struct wlr_scene_tree;

namespace umbriel {
  enum class RegionModifier : uint32_t;

  // Whether a selection can take the pointer and keyboard now, only after the press in progress, or not at all.
  enum class SelectionInput : uint8_t { Ready, WaitForRelease, Blocked };

  // How the user confirmed: with the requested delivery, or with the shortcut for one of them.
  enum class SelectionAction : uint8_t { Default, Copy, Save };

  struct RegionOptions {
    RegionModifier modifier{};
    RegionStyle style;
  };

  // The modal choice of what a screenshot shows: an area, an output or a pixel. While it is up it owns the pointer and
  // the keyboard, which input hands to it.
  class ScreenshotSelection {
  public:
    enum class Mode : uint8_t { Region, Output, Color };

    struct Request {
      Mode mode = Mode::Region;
      // One per output and never empty. Their images stay with the caller until the selection has ended.
      std::vector<CaptureOutput> outputs;
      wlr_box bounds{};
      RegionOptions region;
      // The area to start from, clipped to the bounds.
      wlr_box area{};
      // Wait for a confirmation instead of capturing when the drag ends.
      bool confirm = true;
      RegionOverlay::Shortcuts shortcuts{};
      // Stay hidden until the press in progress has ended.
      bool waitForRelease = false;
      // Reads the picked color. It must outlive the selection.
      wlr_renderer* renderer = nullptr;
    };

    struct Outcome {
      // Empty when nothing was chosen.
      std::optional<SelectionAction> action;
      // The area drawn, also when the user dismissed it. Empty when something else ended the selection.
      wlr_box area{};
      // The chosen entry of Request::outputs.
      size_t output = 0;
      // Empty when the picked pixel could not be read.
      std::optional<uint32_t> color;
    };

    struct Hooks {
      std::function<SelectionInput()> input;
      // The modifiers held on any keyboard.
      std::function<uint32_t()> modifiers;
      std::function<bool()> spaceHeld;
      // The selection takes over the pointer.
      std::function<void()> begun;
      // The cursor shape is stale: motion() has a new one, or the selection returned the pointer.
      std::function<void()> cursorChanged;
    };

    ScreenshotSelection(wlr_scene_tree* parent, const wlr_cursor& pointer, Hooks hooks);
    ~ScreenshotSelection();

    ScreenshotSelection(const ScreenshotSelection&) = delete;
    ScreenshotSelection& operator=(const ScreenshotSelection&) = delete;

    // Whether the pointer and keyboard belong to the selection. Read on every input event.
    bool selecting() const { return m_state == State::Selecting; }
    SelectionInput input() const { return m_hooks.input(); }

    // `done` runs once, when the selection has ended and returned the pointer. It does not run when this fails.
    [[nodiscard]] std::expected<void, const char*> begin(Request request, std::function<void(const Outcome&)> done);
    // A press or drag ended; a selection waiting for that takes over the pointer.
    void resume();
    // Whether a selection was waiting for a release.
    bool cancelWaiting();
    void cancel();

    // Input while selecting().
    void key(uint32_t keysym, uint32_t modifiers);
    void spaceReleased();
    void button(uint32_t button, bool pressed);
    void axis(double delta);
    // Follows the pointer. Returns the shape it takes, empty to hide it.
    const char* motion();

  private:
    enum class State : uint8_t { Idle, WaitingForRelease, Selecting };
    struct Session;

    void confirm(SelectionAction action = SelectionAction::Default);
    void dismiss();
    void finishDrag();
    void end(const Outcome& outcome);

    wlr_scene_tree* m_parent;
    const wlr_cursor& m_pointer;
    Hooks m_hooks;
    State m_state = State::Idle;
    std::unique_ptr<Session> m_session;
  };
} // namespace umbriel
