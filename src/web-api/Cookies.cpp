/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/web-api/Cookies.h"

#include <atomic>

#include "solar/dom/NodeBindingsInternal.h"
#include "solar/html/Frames.h"
#include "solar/url/Origin.h"
#include "solar/url/Parser.h"
#include "solar/url/PublicSuffix.h"
#include "solar/url/UrlApi.h"

namespace solar::webapi {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Value;

namespace {

std::atomic<CookieBackend*> g_backend{nullptr};

class JarCookies final : public CookieBackend {
 public:
  explicit JarCookies(std::shared_ptr<net::CookieJar> jar) : jar_(std::move(jar)) {}
  std::string Get(const std::string& url, bool sameSite) override {
    const std::optional<url::Url> at = url::Parse(url);
    return at ? jar_->HeaderFor(*at, net::CookieRequest{sameSite, false, true}) : std::string();
  }
  void Set(const std::string& url, const std::string& line, bool sameSite) override {
    if (const std::optional<url::Url> at = url::Parse(url)) jar_->Store(*at, line, net::CookieRequest{sameSite, false, true});
  }

 private:
  std::shared_ptr<net::CookieJar> jar_;
};

Value Cookie(Context& ctx, Value, qe::Args args, Value) {
  CookieBackend* backend = g_backend.load();
  if (!backend || args.size() < 3) return qe::FromUtf8(ctx, "");
  // (Whose cookies is the document's to say, not the script's: what it passes for the address is only for a program with no documents.)
  const dom::Document* document = dom::AssociatedDocument(ctx);
  const std::string url = document ? html::CreatorUrl(document) : qe::ToWtf8(ctx, args[0]);
  const std::optional<url::Url> at = url::Parse(url), top = url::Parse(qe::ToWtf8(ctx, args[2]));
  if (!at || (at->scheme != "http" && at->scheme != "https")) return qe::FromUtf8(ctx, "");
  const bool sameSite = top && url::IsSameSite(*at, *top);
  if (args[1].is_null()) return qe::FromWtf8(ctx, backend->Get(url, sameSite));
  backend->Set(url, qe::ToWtf8(ctx, args[1]), sameSite);
  return qe::FromUtf8(ctx, "");
}

}  // namespace

void SetCookieBackend(CookieBackend* backend) { g_backend.store(backend); }

std::unique_ptr<CookieBackend> MakeJarCookies(std::shared_ptr<net::CookieJar> jar) { return std::make_unique<JarCookies>(std::move(jar)); }

void InstallCookieNatives(qe::Realm& realm) {
  if (g_backend.load()) qe::DefineGlobalFunction(realm.GetContext(), "__solarCookie", Cookie, 3);
}

}  // namespace solar::webapi
