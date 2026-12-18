#pragma once

#include <cstdint>

namespace umbriel {

  // libsystemd is loaded at runtime so one build runs with or without systemd. These mirror sd-bus's stable ABI.
  struct sd_bus;
  struct sd_bus_slot;
  struct sd_bus_message;
  struct sd_bus_error {
    const char* name;
    const char* message;
    int needFree;
  };

  using BusReply = int (*)(sd_bus_message*, void*, sd_bus_error*);

  struct SdBus {
    int (*openSystem)(sd_bus**);
    int (*setMethodCallTimeout)(sd_bus*, uint64_t);
    int (*getPropertyString)(sd_bus*, const char*, const char*, const char*, const char*, sd_bus_error*, char**);
    void (*errorFree)(sd_bus_error*);
    sd_bus* (*flushCloseUnref)(sd_bus*);
    sd_bus* (*closeUnref)(sd_bus*);
    int (*callMethodAsync)(
        sd_bus*, sd_bus_slot**, const char*, const char*, const char*, const char*, BusReply, void*, const char*, ...
    );
    int (*messageRead)(sd_bus_message*, const char*, ...);
    const sd_bus_error* (*messageGetError)(sd_bus_message*);
    int (*getFd)(sd_bus*);
    int (*getEvents)(sd_bus*);
    int (*process)(sd_bus*, sd_bus_message**);
  };

  const SdBus* sdBus();

} // namespace umbriel
