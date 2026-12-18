#include "core/sd_bus.h"

#include "core/log.h"

#include <dlfcn.h>
#include <memory>

namespace umbriel {

  namespace {
    constexpr Logger kLog("sd-bus");

    template <typename Fn> bool resolve(void* library, const char* name, Fn& fn) {
      fn = reinterpret_cast<Fn>(dlsym(library, name)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      return fn != nullptr;
    }

  } // namespace

  // Resolve the optional sd-bus API once for the lifetime of the process.
  const SdBus* sdBus() {
    static const std::unique_ptr<SdBus> api = [] -> std::unique_ptr<SdBus> {
      void* library = dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
      if (library == nullptr) {
        library = dlopen("libelogind.so.0", RTLD_NOW | RTLD_LOCAL);
      }
      if (library == nullptr) {
        kLog.debug("sd-bus unavailable: {}", dlerror());
        return nullptr;
      }
      auto loaded = std::make_unique<SdBus>();
      if (!resolve(library, "sd_bus_open_system", loaded->openSystem)
          || !resolve(library, "sd_bus_set_method_call_timeout", loaded->setMethodCallTimeout)
          || !resolve(library, "sd_bus_get_property_string", loaded->getPropertyString)
          || !resolve(library, "sd_bus_error_free", loaded->errorFree)
          || !resolve(library, "sd_bus_flush_close_unref", loaded->flushCloseUnref)
          || !resolve(library, "sd_bus_close_unref", loaded->closeUnref)
          || !resolve(library, "sd_bus_call_method_async", loaded->callMethodAsync)
          || !resolve(library, "sd_bus_message_read", loaded->messageRead)
          || !resolve(library, "sd_bus_message_get_error", loaded->messageGetError)
          || !resolve(library, "sd_bus_get_fd", loaded->getFd)
          || !resolve(library, "sd_bus_get_events", loaded->getEvents)
          || !resolve(library, "sd_bus_process", loaded->process)) {
        kLog.debug("missing required sd-bus symbols: {}", dlerror());
        dlclose(library);
        return nullptr;
      }
      return loaded;
    }();
    return api.get();
  }

} // namespace umbriel
