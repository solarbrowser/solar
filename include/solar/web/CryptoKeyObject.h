/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "solar/web/DomBindingsInternal.h"

namespace solar::web {

// A CryptoKey (src/web-api/js/crypto.js) is a host object, so that it can be serialized (structuredClone, postMessage, IndexedDB). What it is (type, algorithm,
// usages, key bytes) is an object of script's making that only the natives hand out: the page cannot reach the bytes of a key it may not extract.
struct JsCryptoKey : Quanta::DOMObject {
  Quanta::Value state;
  void Visit(Quanta::Visitor& visitor) { visitor.Mark(state); }
};

}  // namespace solar::web
