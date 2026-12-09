/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <optional>
#include <memory>
#include <vector>

#include "quanta/Embed.h"
#include "solar/net/Cors.h"
#include "solar/net/HttpClient.h"
#include "solar/url/Url.h"

namespace solar::web {

struct FetchOperation;

// What fetch() needs from the program around it: a client to send requests with, the page they are made
// on behalf of, and a way to run the script's promise jobs after the network has called into it.
//
// One per realm, made after the realm and gone before it (and before the Isolate): its destructor
// cancels what is still in flight, which needs the realm alive.
class FetchHost {
 public:
  struct Config {
    net::Loop* loop = nullptr;
    net::NetworkService* client = nullptr;  // (what the page asks the network of)
    // The page's URL: relative URLs in script resolve against it, and its origin is the origin of the
    // requests. A realm with no page can use about:blank, and then only absolute URLs work.
    url::Url pageUrl;
    // The page at the top of the window when this realm is a frame of another site's page (its cookies and cache are that page's); unset for the page itself.
    std::optional<url::Url> topUrl;
    // Called after the host has called into script (settling a promise, say), to run the promise jobs
    // that has queued: an Isolate's PerformMicrotaskCheckpoint.
    std::function<void()> afterScript;
    // The TLS settings of the requests, when they are not the shared ones (a private CA to trust).
    std::shared_ptr<net::TlsContext> tls;
  };

  FetchHost(Quanta::Context& ctx, Config config);
  ~FetchHost();

  FetchHost(const FetchHost&) = delete;
  FetchHost& operator=(const FetchHost&) = delete;

  const Config& config() const { return config_; }
  // Runs `work` with this host's realm the one that natives answer for (the network's callbacks come outside any script).
  void InRealm(const std::function<void()>& work);
  // The page's address changed (a frame is given its own).
  void SetPageUrl(const url::Url& address) { config_.pageUrl = address; }
  void SetTopUrl(const url::Url& address) { config_.topUrl = address; }
  Quanta::Context& context() { return *ctx_; }

  // JSON.parse and JSON.stringify as they were when the realm was made, so that a page that replaces
  // them does not change what Response.json and json() do.
  Quanta::Value JsonParse() const { return jsonParse_.Get(); }
  Quanta::Value JsonStringify() const { return jsonStringify_.Get(); }

  // For fetch(): takes the operation, which then lives until it ends.
  void Adopt(std::unique_ptr<FetchOperation> operation);
  // Called when an operation has ended; it is destroyed once the stack it ended on has unwound.
  void Finish(FetchOperation* operation);
  // Whether `operation` is still one of the host's, which one that waits for script must ask.
  bool Owns(const FetchOperation* operation) const;

  // State another API keeps for the realm (WebSocket's connections), found by a key of its own and let go with the host, before the operations are cancelled.
  std::shared_ptr<void> Extension(const void* key) const;
  void SetExtension(const void* key, std::shared_ptr<void> state);

 private:
  Config config_;
  Quanta::Context* ctx_;
  Quanta::Embed::Persistent jsonParse_;
  Quanta::Embed::Persistent jsonStringify_;
  std::vector<std::unique_ptr<FetchOperation>> operations_;
  std::vector<std::pair<const void*, std::shared_ptr<void>>> extensions_;
  // What a deferred task checks before it touches the host, which may be gone by then.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// The host of the realm the calling native belongs to; null if the realm has none.
FetchHost* HostOf(Quanta::Context& ctx);

}  // namespace solar::web
