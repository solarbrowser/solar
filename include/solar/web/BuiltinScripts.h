/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <string>
#include <string_view>
#include <type_traits>

#include "quanta/Embed.h"

namespace solar::web {

// How the browser's own scripts are run in a window's realm. By default each is parsed for the realm; the window layer sets one that keeps what was parsed for
// the windows after the first (the frames of a page), as it does for the scripts it runs itself.
using BuiltinEvaluator = Quanta::Embed::EvaluateResult (*)(Quanta::Embed::Realm& realm, std::string_view source, const std::string& filename);
extern BuiltinEvaluator g_builtinEvaluator;

template <typename Host>
Quanta::Embed::EvaluateResult EvaluateBuiltinScript(Host& host, std::string_view source, const std::string& filename) {
  if constexpr (std::is_same_v<Host, Quanta::Embed::Realm>) {
    if (g_builtinEvaluator) return g_builtinEvaluator(host, source, filename);
  }
  return host.Evaluate(source, filename);
}

}  // namespace solar::web
