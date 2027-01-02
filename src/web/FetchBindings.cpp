/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/web/FetchBindings.h"
#include "solar/web/BuiltinScripts.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#include "solar/web/FetchBindingsInternal.h"
#include "solar/web/Scripts.h"

namespace solar::web {

BuiltinEvaluator g_builtinEvaluator = nullptr;

const std::string& StreamsSource() {
  static const std::string source = [] {
    std::string text;
    for (const char* const* piece = kScriptStreams; *piece; ++piece) text += *piece;
    return text;
  }();
  return source;
}

namespace {

// Realm and Runtime both offer GetContext and Evaluate, which is all setup needs.
template <typename Host>
void Install(Host& host, bool streamsLater = false) {
  DefineEncodingClasses(host.GetContext());
  DefineBlobClasses(host.GetContext());
  DefineFormDataClass(host.GetContext());
  DefineHeadersClass(host.GetContext());
  DefineResponseClass(host.GetContext());
  DefineRequestClass(host.GetContext());
  DefineFetchFunction(host.GetContext());
  DefineSyncFetch(host.GetContext());
  // Web IDL makes @@iterator the same function object as entries, and the embedding surface has no
  // symbol-keyed definitions, so it is installed from script.
  EvaluateBuiltinScript(host, "Headers.prototype[Symbol.iterator] = Headers.prototype.entries; FormData.prototype[Symbol.iterator] = FormData.prototype.entries; Object.setPrototypeOf(File, Blob);", "fetch-iterators.js");

  DefineBodyStreamFunctions(host.GetContext());
  // The streams are a script, run here, after the classes it uses (AbortController among them) exist.
  static const bool eagerStreams = std::getenv("SOLAR_EAGER_STREAMS") != nullptr;
  if (!streamsLater || eagerStreams) {
    const auto result = EvaluateBuiltinScript(host, StreamsSource(), "streams.js");
    if (!result.ok) std::fprintf(stderr, "streams.js: %s\n", result.error.c_str());
  }

  // encodeInto returns a dictionary, a plain object, which a native cannot make; the native does the
  // work and this puts its answer in the shape the standard gives.
  EvaluateBuiltinScript(host, R"JS(
    (function () {
      const native = __solarEncodeInto;
      delete globalThis.__solarEncodeInto;
      const check = TextEncoder.prototype.encode;
      const encodeInto = ({ encodeInto(source, destination) {
        if (!(this instanceof TextEncoder)) throw new TypeError("Illegal invocation");
        if (arguments.length < 2) throw new TypeError("Failed to execute 'encodeInto' on 'TextEncoder': 2 arguments required, but only " + arguments.length + " present.");
        if (Object.prototype.toString.call(destination) !== "[object Uint8Array]") throw new TypeError("Failed to execute 'encodeInto' on 'TextEncoder': parameter 2 is not of type 'Uint8Array'.");
        const result = native(source, destination);
        return { read: result[0], written: result[1] };
      } }).encodeInto;
      Object.defineProperty(TextEncoder.prototype, "encodeInto", { value: encodeInto, writable: true, enumerable: true, configurable: true });
    })();
  )JS", "encoding.js");

}

}  // namespace

void InstallFetchApis(Quanta::Embed::Realm& realm) { Install(realm); }
void InstallFetchApisStreamsLater(Quanta::Embed::Realm& realm) { Install(realm, true); }
void RunWaitingStreams(Quanta::Embed::Realm& realm) {
  Quanta::Context& ctx = realm.GetContext();
  const Quanta::Value global = Quanta::Embed::FromObject(ctx.get_global_object());
  if (!Quanta::Embed::IsCallable(Quanta::Embed::Get(ctx, global, "__solarRegisterBody")) || Quanta::Embed::HasProperty(ctx, global, "ReadableStream")) return;
  const auto result = EvaluateBuiltinScript(realm, StreamsSource(), "streams.js");
  if (!result.ok) std::fprintf(stderr, "streams.js: %s\n", result.error.c_str());
}
void InstallFetchApis(Quanta::Embed::Runtime& runtime) { Install(runtime); }

}  // namespace solar::web
