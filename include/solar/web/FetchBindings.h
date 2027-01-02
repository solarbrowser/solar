/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "quanta/Embed.h"

namespace solar::web {

// Defines the Fetch API's globals in a realm: Headers, and as they are added the rest. A class is
// defined once per realm, so call this for each realm that is to have them.
void InstallFetchApis(Quanta::Embed::Realm& realm);
void InstallFetchApis(Quanta::Embed::Runtime& runtime);
// ... where the streams (ReadableStream and the rest, streams.js) are not run yet: a window's realm, whose InstallWindow makes them wait until the page
// first touches one (html::InstallWindow). The helpers they read are left on the global object for it. SOLAR_EAGER_STREAMS=1 runs them here as before.
void InstallFetchApisStreamsLater(Quanta::Embed::Realm& realm);
// Runs the streams of a realm made by InstallFetchApisStreamsLater that is not to have a window after all (nothing makes them wait then).
void RunWaitingStreams(Quanta::Embed::Realm& realm);
// The text of the streams (streams.js).
const std::string& StreamsSource();

}  // namespace solar::web
