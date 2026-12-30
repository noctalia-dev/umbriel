#pragma once

#include <vector>

namespace umbriel {

  class View;

  // Scratchpad windows fading in and out as they are shown and hidden. A window fading out stays enabled until it is
  // gone.
  class ScratchpadFades {
  public:
    void show(View& view, bool animate);
    void hide(View& view, bool animate);
    // Drops the fade of a window whose visibility no longer changes here.
    void forget(const View* view) { std::erase(m_hiding, view); }
    // Disables the windows that finished fading out. True while any still fades.
    bool settle();

    const std::vector<View*>& hiding() const { return m_hiding; }

  private:
    std::vector<View*> m_hiding;
  };

} // namespace umbriel
