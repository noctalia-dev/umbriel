#include "input/system_keymap.h"

#include "core/log.h"

#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <memory>

namespace umbriel {

  namespace {
    constexpr Logger kLog("keyboard");

    // localed is bus-activated, so the first call may wait for it to start. The compositor blocks meanwhile.
    constexpr uint64_t kLocaledTimeoutUsec = 2'000'000;

    // libsystemd is loaded at runtime so one build runs with or without systemd. These mirror sd-bus's stable ABI.
    struct sd_bus;
    struct sd_bus_error {
      const char* name;
      const char* message;
      int needFree;
    };

    struct SdBus {
      int (*openSystem)(sd_bus**);
      int (*setMethodCallTimeout)(sd_bus*, uint64_t);
      int (*getPropertyString)(sd_bus*, const char*, const char*, const char*, const char*, sd_bus_error*, char**);
      void (*errorFree)(sd_bus_error*);
      sd_bus* (*flushCloseUnref)(sd_bus*);
    };

    template <typename Fn> bool resolve(void* library, const char* name, Fn& fn) {
      fn = reinterpret_cast<Fn>(dlsym(library, name)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      return fn != nullptr;
    }

    // Null without libsystemd; the library then stays unloaded for the process lifetime.
    const SdBus* sdBus() {
      static const std::unique_ptr<SdBus> api = [] -> std::unique_ptr<SdBus> {
        void* library = dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
          kLog.debug("libsystemd unavailable: {}", dlerror());
          return nullptr;
        }
        auto loaded = std::make_unique<SdBus>();
        if (!resolve(library, "sd_bus_open_system", loaded->openSystem)
            || !resolve(library, "sd_bus_set_method_call_timeout", loaded->setMethodCallTimeout)
            || !resolve(library, "sd_bus_get_property_string", loaded->getPropertyString)
            || !resolve(library, "sd_bus_error_free", loaded->errorFree)
            || !resolve(library, "sd_bus_flush_close_unref", loaded->flushCloseUnref)) {
          kLog.debug("libsystemd lacks sd-bus 243 symbols");
          dlclose(library);
          return nullptr;
        }
        return loaded;
      }();
      return api.get();
    }

    // Missing properties read as empty, as localed reports for an unset field.
    bool readProperty(const SdBus& api, sd_bus* bus, const char* name, std::string& value) {
      sd_bus_error error{};
      char* text = nullptr;
      const int result = api.getPropertyString(
          bus, "org.freedesktop.locale1", "/org/freedesktop/locale1", "org.freedesktop.locale1", name, &error, &text
      );
      if (result < 0) {
        kLog.debug("systemd-localed {} unavailable: {}", name, error.message != nullptr ? error.message : "no reply");
        api.errorFree(&error);
        return false;
      }
      value = text != nullptr ? text : "";
      free(text); // NOLINT(cppcoreguidelines-no-malloc): sd-bus hands out a malloc'd string.
      return true;
    }

    bool compiles(const XkbNames& names) {
      xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
      if (context == nullptr) {
        return false;
      }
      const xkb_rule_names rules{
          .rules = nullptr,
          .model = names.model.empty() ? nullptr : names.model.c_str(),
          .layout = names.layout.empty() ? nullptr : names.layout.c_str(),
          .variant = names.variant.empty() ? nullptr : names.variant.c_str(),
          .options = names.options.empty() ? nullptr : names.options.c_str(),
      };
      xkb_keymap* keymap = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
      const bool valid = keymap != nullptr;
      xkb_keymap_unref(keymap);
      xkb_context_unref(context);
      return valid;
    }
  } // namespace

  XkbNames querySystemKeymap() {
    const SdBus* api = sdBus();
    if (api == nullptr) {
      return {};
    }
    sd_bus* rawBus = nullptr;
    if (api->openSystem(&rawBus) < 0) {
      kLog.debug("system bus unavailable; using the libxkbcommon default keymap");
      return {};
    }
    const auto closeBus = [api](sd_bus* bus) { api->flushCloseUnref(bus); };
    const std::unique_ptr<sd_bus, decltype(closeBus)> bus(rawBus, closeBus);
    api->setMethodCallTimeout(bus.get(), kLocaledTimeoutUsec);
    XkbNames names;
    if (!readProperty(*api, bus.get(), "X11Layout", names.layout)
        || !readProperty(*api, bus.get(), "X11Variant", names.variant)
        || !readProperty(*api, bus.get(), "X11Options", names.options)
        || !readProperty(*api, bus.get(), "X11Model", names.model)) {
      return {};
    }
    if (names.empty()) {
      return {};
    }
    if (!compiles(names)) {
      kLog.warn(
          "ignoring systemd-localed keymap layout='{}' variant='{}' options='{}' model='{}' (invalid XKB "
          "configuration)",
          names.layout, names.variant, names.options, names.model
      );
      return {};
    }
    return names;
  }

} // namespace umbriel
