/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <string>

namespace solar::gui {

// Where the computer is, as the system's location service says: GeoClue on Linux (asked over D-Bus; SOLAR_GEOCLUE_BUS=session for a stand-in on the user's bus),
// Windows.Devices.Geolocation on Windows (src/gui/Location.cpp), CoreLocation on macOS (src/gui/LocationMac.mm). Asked on a thread of its own, which calls `done` with true and
// "latitude longitude accuracy" (degrees and metres), or with false and "code message" as a GeolocationPositionError has them.
void LocatePosition(std::function<void(bool, std::string)> done);

}  // namespace solar::gui
