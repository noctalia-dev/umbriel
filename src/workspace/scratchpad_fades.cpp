#include "workspace/scratchpad_fades.h"

#include "config/config.h"
#include "config/store.h"
#include "view/view.h"

#include <algorithm>

namespace umbriel {

  namespace {
    // Presented opacity at or below which a fading window counts as hidden.
    constexpr float kFadedOutOpacity = 0.002F;
  } // namespace

  void ScratchpadFades::show(View& view, bool animate) {
    forget(&view);
    if (animate) {
      const auto& pad = config().animation.scratchpad;
      view.fade().animateTo(1.0F, pad.durationMs, pad.curve);
    } else {
      view.fade().cancel();
      view.opacity().setFadeAlpha(1.0F);
    }
  }

  void ScratchpadFades::hide(View& view, bool animate) {
    const bool hiding = std::ranges::contains(m_hiding, &view);
    // A member already faded out, such as one a single-window pad was not showing, has nothing left to fade.
    if (animate && (hiding || view.opacity().effective() > kFadedOutOpacity)) {
      const auto& pad = config().animation.scratchpad;
      view.setNodeEnabled(true);
      view.fade().animateTo(0.0F, pad.durationMs, pad.curve);
      if (!hiding) {
        m_hiding.push_back(&view);
      }
      return;
    }
    forget(&view);
    view.fade().cancel();
    view.opacity().setFadeAlpha(0.0F);
    view.setNodeEnabled(false);
  }

  bool ScratchpadFades::settle() {
    std::erase_if(m_hiding, [](View* view) {
      if (view->opacity().effective() > kFadedOutOpacity) {
        return false;
      }
      view->setNodeEnabled(false);
      return true;
    });
    return !m_hiding.empty();
  }

} // namespace umbriel
