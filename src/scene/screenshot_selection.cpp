#include "scene/screenshot_selection.h"

#include "config/config.h"
#include "scene/color_pick.h"
#include "scene/region_selection.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <linux/input-event-codes.h>
#include <utility>
#include <variant>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace umbriel {
  struct ScreenshotSelection::Session {
    Session(Request asked, std::function<void(const Outcome&)> finished)
        : request(std::move(asked)), done(std::move(finished)) {
      region.bounds = request.bounds;
      if (request.mode == Mode::Color) {
        controls.emplace<ColorPick>(request.renderer);
      } else if (request.mode == Mode::Region) {
        auto& overlay = std::get<RegionOverlay>(controls);
        overlay.style = request.region.style;
        region.outerMargin = std::max(
            request.region.modifier == RegionModifier::None ? RegionSelection::kEdgeMargin : 15, overlay.handleReach()
        );
        restoreArea();
      }
    }

    void restoreArea() {
      // Clip in wide arithmetic before passing client coordinates to wlroots.
      const auto& bounds = region.bounds;
      const auto& area = request.area;
      const int x = std::max(bounds.x, area.x);
      const int y = std::max(bounds.y, area.y);
      const auto right = std::min<int64_t>(bounds.x + bounds.width, int64_t{area.x} + area.width);
      const auto bottom = std::min<int64_t>(bounds.y + bounds.height, int64_t{area.y} + area.height);
      if (right <= x || bottom <= y) {
        return;
      }
      const wlr_box clipped{x, y, static_cast<int>(right - x), static_cast<int>(bottom - y)};
      if (captureScale(request.outputs, clipped) > 0) {
        region.box = clipped;
      }
    }

    RegionSelection::Modifier modifier(const Hooks& hooks) const {
      using State = RegionSelection::Modifier;
      bool held = false;
      switch (request.region.modifier) {
      case RegionModifier::None:
        return State::None;
      case RegionModifier::Super:
        held = (hooks.modifiers() & WLR_MODIFIER_LOGO) != 0;
        break;
      case RegionModifier::Ctrl:
        held = (hooks.modifiers() & WLR_MODIFIER_CTRL) != 0;
        break;
      case RegionModifier::Alt:
        held = (hooks.modifiers() & WLR_MODIFIER_ALT) != 0;
        break;
      case RegionModifier::Shift:
        held = (hooks.modifiers() & WLR_MODIFIER_SHIFT) != 0;
        break;
      case RegionModifier::Space:
        held = hooks.spaceHeld();
        break;
      }
      return held ? State::Held : State::Released;
    }

    Request request;
    std::function<void(const Outcome&)> done;
    RegionSelection region;
    CaptureOverlay overlay;
    std::variant<RegionOverlay, ColorPick> controls;
    // The output under the pointer when picking one.
    size_t output = 0;
  };

  ScreenshotSelection::ScreenshotSelection(wlr_scene_tree* parent, const wlr_cursor& pointer, Hooks hooks)
      : m_parent(parent), m_pointer(pointer), m_hooks(std::move(hooks)) {}

  ScreenshotSelection::~ScreenshotSelection() = default;

  std::expected<void, const char*>
  ScreenshotSelection::begin(Request request, std::function<void(const Outcome&)> done) {
    auto session = std::make_unique<Session>(std::move(request), std::move(done));
    if (!session->overlay.create(m_parent)
        || !std::visit([&](auto& controls) { return controls.create(session->overlay); }, session->controls)) {
      return std::unexpected("could not create selection");
    }
    for (const auto& output : session->request.outputs) {
      if (output.image != nullptr && !session->overlay.addOutput(output.image, output.box)) {
        return std::unexpected("could not display frozen output");
      }
    }
    m_session = std::move(session);
    // Keep the activation frame, but let the press owner finish on the live desktop (render/screenshot_region).
    if (m_session->request.waitForRelease) {
      m_state = State::WaitingForRelease;
      m_session->overlay.setVisible(false);
    } else {
      m_state = State::Selecting;
      m_hooks.begun();
    }
    return {};
  }

  void ScreenshotSelection::resume() {
    if (m_state != State::WaitingForRelease) {
      return;
    }
    const auto input = m_hooks.input();
    if (input == SelectionInput::Blocked) {
      cancel();
    } else if (input == SelectionInput::Ready) {
      m_state = State::Selecting;
      m_session->overlay.setVisible(true);
      m_hooks.begun();
    }
  }

  bool ScreenshotSelection::cancelWaiting() {
    if (m_state != State::WaitingForRelease) {
      return false;
    }
    cancel();
    return true;
  }

  void ScreenshotSelection::cancel() {
    if (m_session != nullptr) {
      end({});
    }
  }

  void ScreenshotSelection::dismiss() {
    end(
        {.action = std::nullopt,
         .area = m_session->request.mode == Mode::Region ? m_session->region.box : wlr_box{},
         .output = 0,
         .color = std::nullopt}
    );
  }

  void ScreenshotSelection::confirm(SelectionAction action) {
    if (wlr_box_empty(&m_session->region.box)) {
      return;
    }
    const auto* pick = std::get_if<ColorPick>(&m_session->controls);
    end(
        {.action = action,
         .area = m_session->request.mode == Mode::Region ? m_session->region.box : wlr_box{},
         .output = m_session->output,
         .color = pick != nullptr ? pick->color() : std::nullopt}
    );
  }

  void ScreenshotSelection::end(const Outcome& outcome) {
    const auto session = std::move(m_session);
    session->overlay.setVisible(false);
    if (std::exchange(m_state, State::Idle) == State::Selecting) {
      // Restore the ordinary pointer before the caller samples the live scene.
      m_hooks.cursorChanged();
    }
    session->done(outcome);
  }

  void ScreenshotSelection::key(uint32_t keysym, uint32_t modifiers) {
    auto& region = m_session->region;
    const auto& request = m_session->request;
    switch (keysym) {
    case XKB_KEY_Escape:
      dismiss();
      return;
    case XKB_KEY_space:
      if (request.region.modifier == RegionModifier::Space) {
        break;
      }
      [[fallthrough]];
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      confirm();
      return;
    case XKB_KEY_c:
    case XKB_KEY_C:
      if ((modifiers & WLR_MODIFIER_CTRL) && request.shortcuts.copy) {
        confirm(SelectionAction::Copy);
      }
      return;
    case XKB_KEY_s:
    case XKB_KEY_S:
      if ((modifiers & WLR_MODIFIER_CTRL) && request.shortcuts.save) {
        confirm(SelectionAction::Save);
      }
      return;
    case XKB_KEY_a:
    case XKB_KEY_A:
      if (request.mode == Mode::Region && (modifiers & WLR_MODIFIER_CTRL)) {
        region.endDrag();
        region.box = region.bounds;
      }
      break;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
    case XKB_KEY_Up:
    case XKB_KEY_Down:
      if (!region.dragging() && !wlr_box_empty(&region.box)) {
        const int step = modifiers & WLR_MODIFIER_SHIFT ? 10 : 1;
        const int dx = ((keysym == XKB_KEY_Right) - (keysym == XKB_KEY_Left)) * step;
        const int dy = ((keysym == XKB_KEY_Down) - (keysym == XKB_KEY_Up)) * step;
        if (auto* pick = std::get_if<ColorPick>(&m_session->controls)) {
          pick->nudge(dx, dy);
        } else if (request.mode == Mode::Region) {
          region.move(dx, dy);
        }
      }
      break;
    default:
      return;
    }
    m_hooks.cursorChanged();
  }

  void ScreenshotSelection::finishDrag() {
    auto& region = m_session->region;
    region.endDrag();
    if (!m_session->request.confirm && !wlr_box_empty(&region.box)) {
      confirm();
      return;
    }
    m_hooks.cursorChanged();
  }

  void ScreenshotSelection::spaceReleased() {
    if (m_session->request.region.modifier != RegionModifier::Space
        || m_session->modifier(m_hooks) == RegionSelection::Modifier::Held) {
      return;
    }
    // Let go of a move or resize without ending a new selection drawn with the left button.
    if (m_session->region.adjusting()) {
      finishDrag();
    } else {
      m_hooks.cursorChanged();
    }
  }

  void ScreenshotSelection::button(uint32_t button, bool pressed) {
    const bool right = button == BTN_RIGHT;
    if (pressed && right && m_session->request.region.modifier == RegionModifier::None) {
      dismiss();
      return;
    }
    if (button != BTN_LEFT && !right) {
      return;
    }
    if (m_session->request.mode != Mode::Region) {
      if (pressed) {
        motion();
        confirm();
      }
      return;
    }
    auto& region = m_session->region;
    if (pressed) {
      region.press(
          static_cast<int>(std::round(m_pointer.x)), static_cast<int>(std::round(m_pointer.y)),
          m_session->modifier(m_hooks), right
      );
      m_hooks.cursorChanged();
    } else if (region.draggingWith(right)) {
      finishDrag();
    }
  }

  void ScreenshotSelection::axis(double delta) {
    auto* pick = std::get_if<ColorPick>(&m_session->controls);
    if (pick != nullptr && pick->zoom(delta)) {
      m_hooks.cursorChanged();
    }
  }

  const char* ScreenshotSelection::motion() {
    auto& session = *m_session;
    const auto& outputs = session.request.outputs;
    auto& region = session.region;
    const int x = static_cast<int>(std::round(m_pointer.x));
    const int y = static_cast<int>(std::round(m_pointer.y));
    region.motion(x, y);
    const auto it = std::ranges::find_if(outputs, [this](const CaptureOutput& output) {
      return wlr_box_contains_point(&output.box, m_pointer.x, m_pointer.y);
    });
    const auto& output = it == outputs.end() ? outputs.front() : *it;
    if (session.request.mode != Mode::Region) {
      if (it == outputs.end()) {
        region.box = {};
        return "crosshair";
      }
      session.output = static_cast<size_t>(it - outputs.begin());
      region.box = output.box;
      if (auto* pick = std::get_if<ColorPick>(&session.controls)) {
        pick->follow(session.overlay, output, m_pointer.x, m_pointer.y);
        return "";
      }
      std::get<RegionOverlay>(session.controls)
          .update(
              session.overlay,
              {.bounds = region.bounds,
               .selection = output.box,
               .output = output.box,
               .scale = output.scale,
               .labelOutput = output.box,
               .selectionScale = output.scale,
               .pickOutput = true}
          );
      return "pointer";
    }
    // The size stays with the selection when the pointer is on an output the selection does not touch.
    const auto touches = [&region](const CaptureOutput& candidate) {
      wlr_box hit{};
      return wlr_box_intersection(&hit, &region.box, &candidate.box);
    };
    const auto touched = touches(output) ? outputs.end() : std::ranges::find_if(outputs, touches);
    const auto& labelOutput = touched == outputs.end() ? output : *touched;
    std::get<RegionOverlay>(session.controls)
        .update(
            session.overlay,
            {.bounds = region.bounds,
             .selection = region.box,
             .output = output.box,
             .scale = output.scale,
             .labelOutput = labelOutput.box,
             .selectionScale = captureScale(outputs, region.box),
             .confirm = session.request.confirm || !region.dragging(),
             .shortcuts = session.request.shortcuts}
        );
    return region.cursor(x, y, session.modifier(m_hooks));
  }
} // namespace umbriel
