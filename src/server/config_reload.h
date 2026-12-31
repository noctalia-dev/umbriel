#pragma once

#include "config/change.h"
#include "core/dirty.h"
#include "focus/desktop.h"

#include <functional>

struct wlr_renderer;
struct wlr_scene;

namespace umbriel {

  class BackgroundEffectManager;
  class Bindings;
  class Cursor;
  class EffectRegistry;
  class EffectSelections;
  class FocusManager;
  class Gestures;
  class Keyboards;
  class OutputTopology;
  class PointerDevices;
  class Seat;
  class TabletDevices;
  class TouchDevices;

  // Brings the running session in line with the configuration the store published, one invalidated subsystem at a time.
  // A failed load leaves the session alone and only reports why.
  class ConfigReload {
  public:
    // Everything the [input] section configures.
    struct Input {
      Keyboards& keyboards;
      PointerDevices& pointers;
      TabletDevices& tablets;
      TouchDevices& touch;
      Seat& seat;
      Cursor& cursor;
      Gestures& gestures;
      Bindings& bindings;
    };
    // What windows are drawn with. The renderer is asked for each time, because a GPU reset replaces it.
    struct Rendering {
      wlr_scene* scene;
      std::function<wlr_renderer*()> renderer;
      EffectRegistry& effects;
      EffectSelections& selections;
      BackgroundEffectManager& backgroundEffect;
    };
    struct Hooks {
      // A new configuration outranks a display preview nobody confirmed yet.
      std::function<void()> cancelPreview;
      // Shortcuts, or something their review depends on, changed.
      std::function<void()> shortcutsChanged;
#if UMBRIEL_HAS_XWAYLAND
      std::function<void()> generalChanged;
#endif
      std::function<void()> themeChanged;
      // The flat colors behind the desktop and the lock changed.
      std::function<void()> backdropChanged;
      std::function<void(Dirty)> chromeStale;
      // A load ended, well or not: its diagnostics and its set of files are current.
      std::function<void()> loadEnded;
    };

    ConfigReload(
        Desktop desktop, FocusManager& focus, OutputTopology& outputs, Input input, Rendering rendering, Hooks hooks
    );

    ConfigReload(const ConfigReload&) = delete;
    ConfigReload& operator=(const ConfigReload&) = delete;

    void apply(const ConfigReloadResult& result);

    // Drives every output to the state staged for a preview. False when one refused it.
    [[nodiscard]] bool previewOutputs();
    // The previewed output state became the configured one. It is already on screen, so only the rest is applied.
    void acceptPreview(ConfigReloadResult result);

  private:
    enum class OutputState : bool { Configured, Previewed };

    // False when an output refused its state.
    bool applyEffects(const ConfigEffects& effects, OutputState state);
    void endLayoutInteractions();
    void applyEffectPresets(const ConfigEffects& effects);
    void applyBlur();
    void applyInput();
    bool applyOutputs(const ConfigEffects& effects, OutputState state);
    void applyWorkspaces(const ConfigEffects& effects);
    void applyViewChrome();
    void applyScratchpads(const ConfigEffects& effects);
    void applyLayerSurfaces();
    void reconcileDialogs();
    void applyRenderer(const ConfigChange& change);

    Desktop m_desktop;
    FocusManager& m_focus;
    OutputTopology& m_outputs;
    Input m_input;
    Rendering m_rendering;
    Hooks m_hooks;
  };

  // Hands the scene the configured backdrop blur.
  void applyConfiguredBlur(wlr_scene* scene);

} // namespace umbriel
