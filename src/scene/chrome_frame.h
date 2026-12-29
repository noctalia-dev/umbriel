#pragma once

namespace umbriel {

  // How far chrome reaches past each edge of a window's content.
  struct FrameExtension {
    int top = 0;
    int bottom = 0;
    int left = 0;
    int right = 0;
    bool operator==(const FrameExtension&) const = default;
  };

  // Chrome that shares a window's frame: inside its border, as a title bar is, or joined to the border's outer edge.
  struct ChromeFrame {
    FrameExtension extension;
    bool insideBorder = false;
    bool operator==(const ChromeFrame&) const = default;
    // What the border wraps besides the content.
    [[nodiscard]] FrameExtension borderExtension() const { return insideBorder ? extension : FrameExtension{}; }
  };

} // namespace umbriel
