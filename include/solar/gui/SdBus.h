/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <type_traits>

#include <dlfcn.h>

// sd-bus (libsystemd, or elogind's), opened when it is first wanted: only these of it, with its stable ABI. Linux only.
namespace solar::gui {

struct BusError {
  const char* name = nullptr;
  const char* message = nullptr;
  int needFree = 0;
};
struct Bus;
struct Message;
struct SdBus {
  using Handler = int (*)(Message*, void*, BusError*);
  int (*openSystem)(Bus**);
  int (*openUser)(Bus**);
  Bus* (*flushCloseUnref)(Bus*);
  int (*callMethod)(Bus*, const char*, const char*, const char*, const char*, BusError*, Message**, const char*, ...);
  int (*setProperty)(Bus*, const char*, const char*, const char*, const char*, BusError*, const char*, ...);
  int (*getProperty)(Bus*, const char*, const char*, const char*, const char*, BusError*, Message**, const char*);
  int (*getTrivial)(Bus*, const char*, const char*, const char*, const char*, BusError*, char, void*);
  int (*read)(Message*, const char*, ...);
  Message* (*messageUnref)(Message*);
  void (*errorFree)(BusError*);
  int (*process)(Bus*, Message**);
  int (*wait)(Bus*, uint64_t);            // microseconds
  int (*setCallTimeout)(Bus*, uint64_t);  // microseconds
  int (*matchSignal)(Bus*, void**, const char*, const char*, const char*, const char*, Handler, void*);

  bool Open() {
    void* library = dlopen("libsystemd.so.0", RTLD_NOW);
    if (!library) library = dlopen("libelogind.so.0", RTLD_NOW);
    if (!library) return false;
    const auto get = [library](auto& function, const char* name) {
      function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
      return function != nullptr;
    };
    return get(openSystem, "sd_bus_open_system") && get(openUser, "sd_bus_open_user") && get(flushCloseUnref, "sd_bus_flush_close_unref") && get(callMethod, "sd_bus_call_method") &&
           get(setProperty, "sd_bus_set_property") && get(getProperty, "sd_bus_get_property") && get(getTrivial, "sd_bus_get_property_trivial") && get(read, "sd_bus_message_read") &&
           get(messageUnref, "sd_bus_message_unref") && get(errorFree, "sd_bus_error_free") && get(process, "sd_bus_process") && get(wait, "sd_bus_wait") &&
           get(setCallTimeout, "sd_bus_set_method_call_timeout") && get(matchSignal, "sd_bus_match_signal");
  }
};

}  // namespace solar::gui
