/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// (macOS has its own file, LocationMac.mm.)
#ifndef __APPLE__

#include "solar/gui/Location.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <dlfcn.h>
#elif defined(_WIN32) && __has_include(<winrt/Windows.Devices.Geolocation.h>)
#define SOLAR_WINRT_LOCATION 1
#include <winrt/Windows.Devices.Geolocation.h>
#include <winrt/Windows.Foundation.h>
#pragma comment(lib, "windowsapp")
#endif

namespace solar::gui {

namespace {

constexpr const char* kDenied = "1 User denied Geolocation";

std::pair<bool, std::string> Unavailable(const std::string& why) { return {false, "2 " + why}; }

std::pair<bool, std::string> At(double latitude, double longitude, double accuracy) {
  char text[96];
  std::snprintf(text, sizeof(text), "%.8f %.8f %.1f", latitude, longitude, accuracy);
  return {true, text};
}

#if defined(__linux__)

// sd-bus (libsystemd, or elogind's), opened when a position is first asked: only these of it, with its stable ABI.
struct BusError {
  const char* name = nullptr;
  const char* message = nullptr;
  int needFree = 0;
};
struct Bus;
struct Message;
struct SdBus {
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
  int (*setCallTimeout)(Bus*, uint64_t);  // microseconds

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
           get(messageUnref, "sd_bus_message_unref") && get(errorFree, "sd_bus_error_free") && get(process, "sd_bus_process") &&
           get(setCallTimeout, "sd_bus_set_method_call_timeout");
  }
};

constexpr const char* kService = "org.freedesktop.GeoClue2";
constexpr const char* kClient = "org.freedesktop.GeoClue2.Client";
constexpr const char* kLocation = "org.freedesktop.GeoClue2.Location";

std::pair<bool, std::string> Locate() {
  static SdBus sd;
  static const bool have = sd.Open();
  if (!have) return Unavailable("There is no D-Bus library to ask the location service with.");
  const char* which = std::getenv("SOLAR_GEOCLUE_BUS");
  Bus* bus = nullptr;
  if ((which && std::string(which) == "session" ? sd.openUser(&bus) : sd.openSystem(&bus)) < 0) return Unavailable("D-Bus cannot be reached.");
  struct Closing {
    Bus* bus;
    ~Closing() { sd.flushCloseUnref(bus); }
  } closing{bus};
  // (Short of what a page waits: without an agent GeoClue answers nothing, and the page is to hear why rather than only that its time ran out.)
  sd.setCallTimeout(bus, 10'000'000);

  BusError error;
  // (What the bus said of the last call that failed: denied is the user's or the system's no, anything else is that there is no position.)
  const auto failed = [&](const char* what) -> std::pair<bool, std::string> {
    const std::string name = error.name ? error.name : "";
    const std::string message = error.message ? error.message : "";
    sd.errorFree(&error);
    if (name.find("AccessDenied") != std::string::npos) return {false, kDenied};
    if (name.find("ServiceUnknown") != std::string::npos) return Unavailable("The location service (GeoClue) is not installed.");
    // (GeoClue answers a user only while an agent of theirs runs, which it waits for: desktops start one at login.)
    if (name.find("Timeout") != std::string::npos || name.find("NoReply") != std::string::npos) return Unavailable("The location service (GeoClue) did not answer " + std::string(what) + ": is a GeoClue agent running?");
    return Unavailable(std::string(what) + ": " + message);
  };

  Message* reply = nullptr;
  if (sd.callMethod(bus, kService, "/org/freedesktop/GeoClue2/Manager", "org.freedesktop.GeoClue2.Manager", "GetClient", &error, &reply, "") < 0) return failed("GetClient");
  const char* path = nullptr;
  const bool named = sd.read(reply, "o", &path) >= 0 && path;
  const std::string client = named ? path : "";
  sd.messageUnref(reply);
  if (!named) return Unavailable("The location service gave no client.");

  if (sd.setProperty(bus, kService, client.c_str(), kClient, "DesktopId", &error, "s", "solar") < 0) return failed("DesktopId");
  if (sd.setProperty(bus, kService, client.c_str(), kClient, "RequestedAccuracyLevel", &error, "u", uint32_t{8}) < 0) return failed("RequestedAccuracyLevel");
  if (sd.callMethod(bus, kService, client.c_str(), kClient, "Start", &error, nullptr, "") < 0) return failed("Start");
  struct Stopping {
    Bus* bus;
    const std::string& client;
    ~Stopping() { sd.callMethod(bus, kService, client.c_str(), kClient, "Stop", nullptr, nullptr, ""); }
  } stopping{bus, client};

  std::string location = "/";
  for (int tries = 0; location == "/" && tries < 100; ++tries) {
    Message* value = nullptr;
    if (sd.getProperty(bus, kService, client.c_str(), kClient, "Location", &error, &value, "o") < 0) return failed("Location");
    const char* at = nullptr;
    if (sd.read(value, "o", &at) >= 0 && at) location = at;
    sd.messageUnref(value);
    while (sd.process(bus, nullptr) > 0) {
    }
    if (location == "/") std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  if (location == "/") return {false, "3 Timeout expired"};
  double latitude = 0, longitude = 0, accuracy = 0;
  if (sd.getTrivial(bus, kService, location.c_str(), kLocation, "Latitude", &error, 'd', &latitude) < 0 ||
      sd.getTrivial(bus, kService, location.c_str(), kLocation, "Longitude", &error, 'd', &longitude) < 0 ||
      sd.getTrivial(bus, kService, location.c_str(), kLocation, "Accuracy", &error, 'd', &accuracy) < 0) {
    return failed("Location");
  }
  return At(latitude, longitude, accuracy);
}

#elif defined(SOLAR_WINRT_LOCATION)

std::pair<bool, std::string> Locate() {
  using namespace winrt::Windows::Devices::Geolocation;
  try {
    winrt::init_apartment();
    if (Geolocator::RequestAccessAsync().get() != GeolocationAccessStatus::Allowed) return {false, kDenied};
    Geolocator locator;
    locator.DesiredAccuracy(PositionAccuracy::High);
    const Geocoordinate at = locator.GetGeopositionAsync().get().Coordinate();
    const BasicGeoposition position = at.Point().Position();
    return At(position.Latitude, position.Longitude, at.Accuracy());
  } catch (const winrt::hresult_error& error) {
    return Unavailable(winrt::to_string(error.message()));
  }
}

#else

std::pair<bool, std::string> Locate() { return Unavailable("This build has no location service."); }

#endif

}  // namespace

void LocatePosition(std::function<void(bool, std::string)> done) {
  std::thread([done = std::move(done)] {
    const std::pair<bool, std::string> answer = Locate();
    done(answer.first, answer.second);
  }).detach();
}

}  // namespace solar::gui

#endif  // __APPLE__
