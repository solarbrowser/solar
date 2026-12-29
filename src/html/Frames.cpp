/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <chrono>
#include <fstream>
#include "solar/dom/Damage.h"
#include "solar/dom/MediaHook.h"
#include "solar/html/Frames.h"
#include "solar/net/PageFetch.h"
#include "solar/html/Encodings.h"

#include <functional>
#include <map>
#include <tuple>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <regex>

#include "solar/dom/CustomElements.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/html/HtmlBindings.h"
#include "solar/html/Parser.h"
#include "solar/css/Cssom.h"
#include "solar/css/Style.h"
#include "solar/html/Csp.h"
#include "solar/html/Errors.h"
#include "solar/html/Modules.h"
#include "solar/html/Reflect.h"
#include "solar/html/TreeBuilder.h"
#include "solar/html/Xml.h"
#include "solar/web/BlobUrls.h"
#include "solar/web/DomBindingsInternal.h"
#include "solar/web/ErrorReporting.h"
#include "solar/web/Messaging.h"
#include "solar/url/Origin.h"
#include "solar/url/Parser.h"
#include "solar/url/Serializer.h"

namespace solar::html {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Object;
using Quanta::Value;

namespace {

FrameEnvironment* g_environment = nullptr;

bool IsIframe(const dom::Node* node) {
  const dom::Element* element = dom::AsElement(node);
  return element && element->IsHtml("iframe");
}

// The address that relative ones in a document are made absolute against: its own, or for a document with none of
// its own (about:srcdoc), the one of the page it is in.
std::string FallbackBaseOf(const dom::Document* document);

std::string Resolve(const std::string& relative, const std::string& base);

// The document base URL: the href of the first base element that has one, taken against the address (or the parent's base for
// about:blank), and that address when there is none.
std::string BaseOf(const dom::Document* document) {
  static std::map<const dom::Document*, std::tuple<uint64_t, std::string, std::string>> cache;  // tree version, address, base
  const auto found = cache.find(document);
  if (found != cache.end() && std::get<0>(found->second) == dom::BaseVersion() && std::get<1>(found->second) == document->url) return std::get<2>(found->second);
  std::string base = FallbackBaseOf(document);
  for (dom::Node* node = document->firstChild; node; node = node->NextInTree(const_cast<dom::Document*>(document))) {
    dom::Element* element = dom::AsElement(node);
    if (!element || !element->IsHtml("base")) continue;
    if (const dom::Attr* href = element->FindAttribute("", "href")) {
      base = Resolve(href->value, base);
      break;
    }
  }
  cache[document] = {dom::BaseVersion(), document->url, base};
  return base;
}

std::string FallbackBaseOf(const dom::Document* document) {
  if (!document->inheritedBase.empty() && document->url.starts_with("about:")) return document->inheritedBase;
  if (document->url.starts_with("about:") && document->frameElement && document->frameElement->nodeDocument && document->frameElement->nodeDocument != document) {
    return BaseOf(document->frameElement->nodeDocument);
  }
  return document->url;
}

std::string Resolve(const std::string& relative, const std::string& base) {
  std::optional<url::Url> baseUrl = url::Parse(base);
  std::optional<url::Url> parsed = url::Parse(relative, baseUrl ? &*baseUrl : nullptr);
  return parsed ? url::Serialize(*parsed) : relative;
}

}  // namespace

std::string DocumentBaseUrl(const dom::Document* document) { return BaseOf(document); }

std::string CreatorUrl(const dom::Document* document) {
  while (document->url.starts_with("about:") && document->frameElement && document->frameElement->nodeDocument && document->frameElement->nodeDocument != document) {
    if (const dom::Attr* sandbox = document->frameElement->FindAttribute("", "sandbox")) {
      std::string tokens = sandbox->value;
      for (char& c : tokens) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 0x20) : c;
      if (tokens.find("allow-same-origin") == std::string::npos) return "about:blank";
    }
    document = document->frameElement->nodeDocument;
  }
  if (document->url.starts_with("about:") && !document->inheritedBase.empty()) return document->inheritedBase;
  return document->url;
}

std::optional<std::string> LoadResource(const std::string& url) {
  if (url.starts_with("blob:")) {
    if (auto blob = web::LookupBlobUrl(url)) return *blob->data;
    return std::nullopt;
  }
  if (url.starts_with("data:")) return DecodeDataUrlText(url);
  return g_environment ? g_environment->Load(url) : std::nullopt;
}

// A script or a style sheet: a subresource with no CORS.
std::optional<std::string> LoadNoCorsResource(const std::string& url, bool styleSheet = false) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) return LoadResource(url);
  return g_environment->LoadNoCors(url, styleSheet);
}

std::shared_ptr<const std::string> LoadNoCorsSharedResource(const std::string& url) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) {
    std::optional<std::string> text = LoadResource(url);
    return text ? std::make_shared<const std::string>(std::move(*text)) : nullptr;
  }
  return g_environment->LoadNoCorsShared(url, false);
}

std::shared_ptr<const std::string> LoadModuleSharedResource(const std::string& url) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) {
    std::optional<std::string> text = LoadResource(url);
    return text ? std::make_shared<const std::string>(std::move(*text)) : nullptr;
  }
  return g_environment->LoadModuleShared(url);
}

void LoadModuleSharedResourceAsync(const std::string& url, std::function<void(std::shared_ptr<const std::string>)> done) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) {
    done(LoadModuleSharedResource(url));
    return;
  }
  g_environment->LoadModuleSharedAsync(url, std::move(done));
}

// A module script: asked for with CORS.
std::optional<std::string> LoadModuleResource(const std::string& url) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) return LoadResource(url);
  return g_environment->LoadModule(url);
}

// A font: asked for with CORS.
std::optional<std::string> LoadFontResource(const std::string& url) {
  if (url.starts_with("blob:") || url.starts_with("data:") || !g_environment) return LoadResource(url);
  return g_environment->LoadFont(url);
}

void PrefetchResource(const std::string& url) {
  if (g_environment && (url.starts_with("http://") || url.starts_with("https://"))) g_environment->Prefetch(url);
}

namespace {
thread_local int g_sheetLoads = 0;
}  // namespace

bool LoadingStyleSheet() { return g_sheetLoads > 0; }

// The text of a style sheet: it is a resource whose wait the page must not be shown through (it is not drawn before its rules are known).
std::optional<std::string> LoadSheetResource(const std::string& url) {
  ++g_sheetLoads;
  std::optional<std::string> text = LoadNoCorsResource(url, true);
  --g_sheetLoads;
  return text;
}

namespace reflect {
std::string ResolveAgainst(const dom::Element* element, const std::string& value) {
  return element->nodeDocument ? Resolve(value, BaseOf(element->nodeDocument)) : value;
}
}  // namespace reflect

namespace {

// ---- Firing events and tasks, in script ----

// What the window script hands over: (target, type) => target.dispatchEvent(new Event(type)).
void FireEvent(Context& ctx, dom::Node* target, const char* type) {
  Object* holder = dom::RealmHolder(ctx);
  if (!holder) return;
  Value fire = qe::Get(ctx, qe::FromObject(holder), "fireEvent");
  if (!qe::IsCallable(fire)) return;
  Value arguments[] = {qe::FromObject(target), qe::FromUtf8(ctx, type)};
  qe::Call(ctx, fire, qe::Undefined(), qe::Args(arguments, 2));
  if (qe::HasException(ctx)) ctx.clear_exception();
}

// A task of the realm the document is in, which keeps `element` alive until it has run.
void QueueTask(dom::Document* document, const char* label, dom::Element* element, std::function<void()> work) {
  if (!document || !document->realm || !document->context) return;
  auto keep = std::make_shared<qe::Persistent>(*document->context, qe::FromObject(element));
  document->realm->EnqueueTask(label, [keep, work = std::move(work)] { work(); });
}

// ---- Loading a page ----

bool LoadPageIn(Quanta::Embed::Realm& realm, dom::Document* document, const std::string& markup, const std::string& contentType, const std::function<bool(std::string&)>* stream = nullptr);
void CompleteLoad(Quanta::Embed::Realm& realm, dom::Document* document, bool notifyFrame);

// What kind of script an element is, as the standard works it out from type and language: "module", "importmap", "text/javascript" for a classic script (any of the types that are JavaScript's), or
// the type it has, which is not a script to run.
std::string LowerType(const dom::Element* script) {
  const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; };
  const auto lower = [](std::string v) { for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return v; };
  std::string value;
  bool fromType = false;
  if (const dom::Attr* type = script->FindAttribute("", "type")) {
    value = type->value;
    if (value.empty()) return "text/javascript";
    fromType = true;
  } else if (const dom::Attr* language = script->FindAttribute("", "language")) {
    if (language->value.empty()) return "text/javascript";
    value = "text/" + language->value;
  } else {
    return "text/javascript";
  }
  value = lower(value);
  if (value == "module" || value == "importmap") return value;
  // (module is exact; a JavaScript type is looked at without the white space round it.)
  std::string essence = value.substr(0, value.find(';'));
  if (fromType) {
    size_t from = 0;
    while (from < essence.size() && isSpace(essence[from])) ++from;
    essence = essence.substr(from);
    while (!essence.empty() && isSpace(essence.back())) essence.pop_back();
  }
  static const char* const javascript[] = {"application/ecmascript", "application/javascript", "application/x-ecmascript", "application/x-javascript", "text/ecmascript", "text/javascript",
                                           "text/javascript1.0", "text/javascript1.1", "text/javascript1.2", "text/javascript1.3", "text/javascript1.4", "text/javascript1.5", "text/jscript", "text/livescript",
                                           "text/x-ecmascript", "text/x-javascript"};
  for (const char* type : javascript) if (essence == type) return "text/javascript";
  return value;
}

// Whether the document's policy lets this script run. An external one that is refused fires error at its element.
bool ScriptAllowed(Context& ctx, dom::Document* document, dom::Element* script, const std::string* address) {
  const dom::Attr* nonce = script->FindAttribute("", "nonce");
  const std::string value = nonce ? nonce->value : "";
  const bool allowed = address ? csp::AllowsScriptUrl(document, *address, value) : csp::AllowsInlineScript(document, value);
  if (!allowed && address) FireEvent(ctx, script, "error");
  return allowed;
}

// A module script: an inline one is the module of the document at an address of its own, one with a source is fetched
// with the modules it imports. What stopped it, if anything, is told as a script that failed.
bool StartModuleScript(Quanta::Embed::Realm& realm, dom::Document* document, dom::Element* script) {
  Context& ctx = realm.GetContext();
  Value promise;
  if (const dom::Attr* source = script->FindAttribute("", "src")) {
    const std::string address = Resolve(source->value, BaseOf(document));
    if (g_environment && g_environment->SkipScript(address)) return true;
    if (!ScriptAllowed(ctx, document, script, &address)) return true;
    promise = realm.ImportModule(address, "", "");
  } else {
    if (!ScriptAllowed(ctx, document, script, nullptr)) return true;
    promise = realm.EvaluateModule(script->DescendantText(), InlineModuleUrl(document));
  }
  if (qe::HasException(ctx)) {
    const Value exception = ctx.get_exception();
    const qe::ErrorInfo info = qe::InspectError(ctx, exception);
    ctx.clear_exception();
    const bool handled = ReportError(ctx, exception, info);
    if (!handled && g_environment) g_environment->ScriptFailed(info.name + ": " + info.message);
    return handled;
  }
  if (g_environment) g_environment->RunJobs();
  const qe::ObjectInfo state = qe::Inspect(ctx, promise);
  const bool external = script->FindAttribute("", "src") != nullptr;
  if (state.is_object && state.kind == qe::ObjectKind::Promise && state.promise_state == qe::PromiseState::Rejected) {
    if (external) FireEvent(ctx, script, "error");
    const qe::ErrorInfo info = qe::InspectError(ctx, state.promise_result);
    const bool handled = ReportError(ctx, state.promise_result, info);
    if (!handled && g_environment) {
      const std::string where = info.filename.empty() ? "" : " (" + VisibleModuleUrl(info.filename) + (info.line ? ":" + std::to_string(info.line) : "") + ")";
      g_environment->ScriptFailed((info.name.empty() ? "Error" : info.name) + ": " + info.message + where);
    }
    return handled;
  }
  if (external) FireEvent(ctx, script, "load");
  return true;
}

double g_scriptMs = 0;

bool RunScript(Quanta::Embed::Realm& realm, dom::Document* document, dom::Element* script) {
  if (realm.GlobalDropped()) return false;  // (a page that was left: a script of it that finishes loading now runs against an emptied global)
  const std::string kind = LowerType(script);
  // An import map is read, not run.
  if (kind == "importmap") {
    std::string error;
    if (!RegisterImportMap(realm, document, script->DescendantText(), error)) {
      if (g_environment) g_environment->ScriptFailed("import map: " + error);
      return false;
    }
    return true;
  }
  if (kind == "module") return StartModuleScript(realm, document, script);
  // A script for browsers without modules is not for this one.
  if (script->FindAttribute("", "nomodule")) return true;
  // Anything else that has a type is data, which the page reads itself.
  if (kind != "text/javascript") return true;
  std::string code, filename = document->url;
  std::string_view inlineText;
  bool useInline = false;
  std::shared_ptr<const std::string> shared;  // a script with an address: the text as it is kept (by the environment, for the next page), not a copy of it
  if (const dom::Attr* source = script->FindAttribute("", "src")) {
    const std::string address = Resolve(source->value, BaseOf(document));
    if (g_environment && g_environment->SkipScript(address)) return true;
    if (!ScriptAllowed(realm.GetContext(), document, script, &address)) return true;
    std::shared_ptr<const std::string> loaded = LoadNoCorsSharedResource(address);  // (a data: or blob: address is read here, not asked of the environment)
    if (!loaded) {
      if (g_environment) g_environment->ScriptFailed("cannot load script " + source->value);
      FireEvent(realm.GetContext(), script, "error");
      return false;
    }
    shared = std::move(loaded);
    filename = address;
    // (What changes or looks at the text is for the one who tries it: it works on a copy.)
    if (std::getenv("SOLAR_PATCH_RE") || std::getenv("SOLAR_DUMP_SCRIPTS") || std::getenv("SOLAR_REPLACE")) {
      code = *shared;
      shared.reset();
    }
    // (SOLAR_PATCH_RE and SOLAR_PATCH_TO: a regular expression and its replacement are applied to the scripts of the pages, for finding what a script does that is made to be unreadable.)
    // (SOLAR_PATCH_RE2 and SOLAR_PATCH_TO2, and so on up to 4: more of them, applied in order.)
    for (const char* suffix : {"", "2", "3", "4"}) {
      const char* re = std::getenv((std::string("SOLAR_PATCH_RE") + suffix).c_str());
      if (!re) continue;
      const char* to = std::getenv((std::string("SOLAR_PATCH_TO") + suffix).c_str());
      try {
        code = std::regex_replace(code, std::regex(re), to ? to : "");
      } catch (const std::exception&) {}
    }
    // (SOLAR_DUMP_SCRIPTS=directory: the scripts that run are kept there, for looking at a column an error names.)
    if (const char* dump = std::getenv("SOLAR_DUMP_SCRIPTS")) {
      static int counter = 0;
      if (FILE* out = std::fopen((std::string(dump) + "/script-" + std::to_string(counter++) + ".js").c_str(), "wb")) {
        std::fwrite(code.data(), 1, code.size(), out);
        std::fclose(out);
      }
    }
  } else {
    if (!ScriptAllowed(realm.GetContext(), document, script, nullptr)) return true;
    // (A script that is one text, as a parsed one is, is run from that text: a copy of it was as big as the script, on top of the engine's own.)
    const dom::Node* only = script->firstChild;
    if (only && !only->nextSibling && only->IsText() && !std::getenv("SOLAR_REPLACE") && !std::getenv("SOLAR_DUMP_SCRIPTS")) {
      inlineText = static_cast<const dom::CharacterData*>(only)->data;
      useInline = true;
    } else {
      code = script->DescendantText();
    }
  }
  // SOLAR_REPLACE="old|||new" replaces the first `old` in each script before it runs, for trying a change in what a site sent.
  if (const char* replace = std::getenv("SOLAR_REPLACE")) {
    const std::string spec = replace;
    const size_t bar = spec.find("|||");
    if (bar != std::string::npos) {
      const size_t at = code.find(spec.substr(0, bar));
      if (at != std::string::npos) code.replace(at, bar, spec.substr(bar + 3));
    }
  }
  // SOLAR_DUMP_SCRIPTS=dir writes each classic script that runs to dir/N.js, for looking at what a site ran.
  if (const char* dumpDir = std::getenv("SOLAR_DUMP_SCRIPTS")) {
    static int dumped = 0;
    std::ofstream out(std::string(dumpDir) + "/" + std::to_string(++dumped) + ".js", std::ios::binary);
    out << "// " << filename << "\n" << code;
  }
  // A script in a shadow tree is not the document's current script.
  const dom::Node* root = script->Root();
  const bool inDocument = !(root->IsFragment() && static_cast<const dom::DocumentFragment*>(root)->isShadowRoot);
  // While it runs, the current script is it, or none if it is in a shadow tree; and then what it was.
  dom::Element* previous = document->currentScript;
  document->currentScript = inDocument ? script : nullptr;
  // A script that is loaded from an address can be compiled once and run in every realm that has it.
  std::shared_ptr<qe::Script> compiled = script->FindAttribute("", "src") && g_environment ? (shared ? g_environment->CompileScript(filename, shared) : g_environment->CompileScript(filename, code)) : nullptr;
  const auto scriptStart = std::chrono::steady_clock::now();
  const qe::EvaluateResult result = compiled ? realm.EvaluateScript(*compiled) : realm.Evaluate(shared ? std::string_view(*shared) : useInline ? inlineText : std::string_view(code), filename);
  g_scriptMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scriptStart).count();
  document->currentScript = previous;
  if (g_environment) g_environment->RunJobs();
  bool failed = !result.ok;
  if (failed) {
    // The exception is reported to the window, which a page may be handling; only one nobody handles fails the page.
    qe::ErrorInfo info = qe::InspectError(realm.GetContext(), result.exception);
    if (info.filename.empty()) info.filename = result.filename;
    if (info.line == 0) {
      info.line = result.line;
      info.column = result.column;
    }
    const bool handled = ReportError(realm.GetContext(), result.exception, info);
    if (handled) failed = false;
    else if (g_environment) g_environment->ScriptFailed(result.error);
  }
  // A script with a source tells its element that it is done.
  if (script->FindAttribute("", "src")) FireEvent(realm.GetContext(), script, "load");
  return !failed;
}

// A frame's page has finished loading, or has given up: the iframe fires load, and what waited for it goes on.
// What the window's load event waits for: frames, and the sheets of link and style elements that are loading.
void ResumeLoad(dom::Document* document) {
  if (document->pendingFrameLoads > 0) --document->pendingFrameLoads;
  if (document->pendingFrameLoads == 0 && document->whenFramesLoaded) {
    std::function<void()> next = std::move(document->whenFramesLoaded);
    document->whenFramesLoaded = nullptr;
    next();
  }
}

bool DelayLoad(dom::Document* document) {
  if (document->readyState == "complete") return false;
  ++document->pendingFrameLoads;
  return true;
}

void FrameFinished(dom::Element* iframe, bool fire) {
  dom::Document* parent = iframe->nodeDocument;
  if (!parent) return;
  if (fire && parent->context) FireEvent(*parent->context, iframe, "load");
  ResumeLoad(parent);
}

// ---- Nested browsing contexts ----

void RunAs(Quanta::Embed::Realm& realm, const std::function<void()>& work) { realm.Run(work); }

struct FrameContext {
  Quanta::Embed::Realm* realm = nullptr;
  dom::Document* document = nullptr;
};

// A realm with a window and an (empty, so far) document for the iframe.
std::optional<FrameContext> MakeContext(dom::Element* iframe, const std::string& url, Quanta::Object* reuseProxy = nullptr) {
  if (!g_environment) return std::nullopt;
  Quanta::Embed::Realm* realm = g_environment->CreateRealm();
  if (!realm) return std::nullopt;
  dom::Document* document = nullptr;
  RunAs(*realm, [&] {
    Context& ctx = realm->GetContext();
    document = dom::NewDocument(ctx, true);
    document->url = url;
    document->frameElement = iframe;
    InstallWindow(*realm, document, reuseProxy);
  });
  if (!document) return std::nullopt;
  // (An about: frame asks the network as the document that made it, not as the page at the top.)
  g_environment->SetRealmUrl(realm, CreatorUrl(document));
  // The frame's browsing context has the name its iframe gives it, so window.name says it (a page looks itself up by it in its parent's frames).
  if (const dom::Attr* name = iframe->FindAttribute("", "name"); name && !name->value.empty()) {
    std::string quoted = "name = \"";
    for (char c : name->value) {
      if (c == '\\' || c == '"') quoted.push_back('\\');
      if (c == '\n') { quoted += "\\n"; continue; }
      if (c == '\r') { quoted += "\\r"; continue; }
      quoted.push_back(c);
    }
    quoted += "\";";
    RunAs(*realm, [&] { realm->Evaluate(quoted, "frame-name"); });
  }
  return FrameContext{realm, document};
}

void Adopt(dom::Element* iframe, const FrameContext& context) {
  iframe->MakeX().frameBlankPending = false;
  iframe->MakeX().contentDocument = context.document;
  iframe->MakeX().contentWindow = context.document->globalObject;
  iframe->NoteWrite();
}

void RunFrameLoad(dom::Element* iframe, uint64_t load);

// A navigation that a script asked of a frame (the frame's own document went to another address): it waits here for the task that loads it.
std::map<dom::Element*, FrameEnvironment::NavigationRequest>& PendingFrameNavigations() {
  static std::map<dom::Element*, FrameEnvironment::NavigationRequest> pending;
  return pending;
}

std::string LowerEarly(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 0x20) : c;
  return out;
}

// The referrer policy a document has for what it asks for: the content of its meta name=referrer, else empty (the default).
std::string DocumentReferrerPolicy(const dom::Document* document) {
  std::string found;
  std::function<void(const dom::Node*)> walk = [&](const dom::Node* node) {
    for (const dom::Node* child = node->firstChild; child && found.empty(); child = child->nextSibling) {
      if (child->IsElement()) {
        const dom::Element* element = static_cast<const dom::Element*>(child);
        if (element->IsHtml("meta")) {
          const dom::Attr* name = element->FindAttribute("", "name");
          const dom::Attr* content = element->FindAttribute("", "content");
          if (name && content && LowerEarly(name->value) == "referrer") found = LowerEarly(content->value);
        }
        walk(child);
      }
    }
  };
  walk(document);
  return found;
}

void StartLoad(dom::Element* iframe) {
  dom::Document* parent = iframe->nodeDocument;
  if (!parent || !parent->context) return;
  ++iframe->MakeX().frameLoad;
  ++parent->pendingFrameLoads;
  QueueTask(parent, "iframe load", iframe, [iframe, load = iframe->X().frameLoad] { RunFrameLoad(iframe, load); });
}

// The initial about:blank document of a frame: an empty page, which is complete at once.
void MakeInitialBlank(dom::Element* iframe) {
  std::optional<FrameContext> context = MakeContext(iframe, "about:blank");
  if (!context) return;
  RunAs(*context->realm, [&] {
    ParseDocument(context->realm->GetContext(), context->document, "", ScriptingMode::Normal);
    context->document->readyState = "complete";
  });
  Adopt(iframe, *context);
}

// "create a new nested browsing context", and start what the iframe's attributes say to load in it. (Its initial about:blank document is made when it is first
// asked for: see EnsureFrameDocument.)
void CreateContext(dom::Element* iframe) {
  static const bool eager = std::getenv("SOLAR_EAGER_BLANK_FRAMES") != nullptr;
  dom::Document* parent = iframe->nodeDocument;
  if (!parent || !parent->window || iframe->X().contentDocument || iframe->X().frameBlankPending) return;
  if (eager) {
    MakeInitialBlank(iframe);
    if (!iframe->X().contentDocument) return;
  } else {
    iframe->MakeX().frameBlankPending = true;
  }
  StartLoad(iframe);
}

void DiscardContext(dom::Element* iframe) {
  if (iframe->X().frameBlankPending) {
    // (Nothing was made of it: the load it waited for counts no more.)
    iframe->MakeX().frameBlankPending = false;
    ++iframe->MakeX().frameLoad;
    iframe->NoteWrite();
    return;
  }
  if (!iframe->X().contentDocument) return;
  // The document is going: its window is told (a service worker is told by the page that it is no client of it any more).
  if (iframe->X().contentDocument->context) {
    if (Quanta::Embed::Realm* realm = Quanta::Embed::Realm::FromContext(*iframe->X().contentDocument->context)) {
      RunAs(*realm, [&] { realm->Evaluate("dispatchEvent(new Event('pagehide'));", "pagehide"); });
    }
  }
  if (iframe->X().contentDocument->url.starts_with("about:")) iframe->X().contentDocument->inheritedBase = BaseOf(iframe->X().contentDocument);
  iframe->X().contentDocument->frameElement = nullptr;
  if (iframe->extras) iframe->extras->contentDocument = nullptr;
  if (iframe->extras) iframe->extras->contentWindow = nullptr;
  ++iframe->MakeX().frameLoad;
  iframe->NoteWrite();
}

// The elements of a tree, shadow trees included, that are HTML elements of this name.
std::vector<dom::Element*> HtmlElementsIn(dom::Node* root, std::string_view name) {
  std::vector<dom::Element*> found;
  for (dom::Node* node = root; node; node = node->NextInTree(root)) {
    if (dom::Element* element = dom::AsElement(node)) {
      if (element->IsHtml(name)) found.push_back(element);
      // (The shadow root of the view the walk is in: the tree is walked as it was committed, and a shadow root that came since is not in it, nor what it holds.)
      if (dom::ShadowRoot* shadow = element->ShadowRootInView()) {
        for (dom::Element* inner : HtmlElementsIn(shadow, name)) found.push_back(inner);
      }
    }
  }
  return found;
}

std::vector<dom::Element*> IframesIn(dom::Node* root) { return HtmlElementsIn(root, "iframe"); }

// The elements of a tree that an insertion or a removal has to see to, found in one walk (it was a walk of the whole of what came for each kind: a page that puts a thousand nodes in at a time
// walked them five times for each).
struct Watched {
  std::vector<dom::Element*> styles, links, metas, iframes, scripts;
};
void WatchedIn(dom::Node* root, Watched& out) {
  for (dom::Node* node = root; node; node = node->NextInTree(root)) {
    dom::Element* element = dom::AsElement(node);
    if (!element) continue;
    if (element->IsHtml()) {
      const std::string& name = element->localName;
      switch (name.size()) {
        case 4: if (name == "link") out.links.push_back(element); else if (name == "meta") out.metas.push_back(element); break;
        case 5: if (name == "style") out.styles.push_back(element); break;
        case 6: if (name == "script") out.scripts.push_back(element); else if (name == "iframe") out.iframes.push_back(element); break;
        default: break;
      }
    }
    if (dom::ShadowRoot* shadow = element->ShadowRootInView()) WatchedIn(shadow, out);
  }
}

// How many times an iframe has gone into or out of a tree (the insertion and removing steps see every one that does).
uint64_t g_iframeChanges = 1;

// The iframes of a document, kept until one comes or goes: every layout asks, and walking all the nodes of the page after each change of it was a hundredth to a fiftieth of what a
// busy page spends. (As the tree was committed it is kept while the committed tree is the same: what has come or gone since is not in it.)
std::vector<dom::Element*> IframesOfDocument(dom::Document* document) {
  struct Kept {
    dom::Document* document = nullptr;
    uint64_t root = 0, version = 0;
    std::vector<dom::Element*> list;
  };
  static Kept live, committed;
  Kept& kept = dom::InCommittedView() ? committed : live;
  const dom::Element* top = document ? document->DocumentElement() : nullptr;
  if (!top) return {};
  const uint64_t version = dom::InCommittedView() ? dom::StructureVersion() : g_iframeChanges * 1000003 + dom::MoveCount();
  // (The root element too: another document can be where one was.)
  if (kept.document != document || kept.root != top->serial || kept.version != version) {
    kept.list = IframesIn(document);
    kept.document = document;
    kept.root = top->serial;
    kept.version = version;
  }
  return kept.list;
}

// "prepare the script element" for one that script made and put in a document: an inline script runs now, and one with
// a source, as a task of its own once it is loaded.
void PrepareScript(dom::Element* script) {
  if (script->X().scriptStarted || script->X().scriptParserInserted) return;
  dom::Document* document = script->nodeDocument;
  if (!document || !document->window || !document->realm || !document->context) return;
  const bool hasSource = script->FindAttribute("", "src") != nullptr;
  if (!hasSource && !script->HasDescendantText()) return;
  script->MakeX().scriptStarted = true;
  // A classic script with a source that is async (the default for one a page makes) starts to come now and runs, as a task, when it is here: waiting for it where it runs would hold
  // the page, and every script that is waited for in the middle of that wait, until this one and all of those have arrived.
  if (hasSource && g_environment && LowerType(script) == "text/javascript" && !script->FindAttribute("", "nomodule") && (script->X().scriptForceAsync || script->FindAttribute("", "async"))) {
    const dom::Attr* source = script->FindAttribute("", "src");
    const std::string address = Resolve(source->value, BaseOf(document));
    if (!address.empty() && !g_environment->SkipScript(address)) {
      dom::Document* owner = document;
      if (g_environment->WhenScriptReady(address, [owner, script] {
            QueueTask(owner, "script", script, [script] {
              if (script->nodeDocument && script->nodeDocument->realm) RunScript(*script->nodeDocument->realm, script->nodeDocument, script);
            });
          })) {
        // (kept alive until it is ready: a script that is taken out of the tree meanwhile still runs, as the standard has it)
        return;
      }
    }
  }
  // A module script, and one with a source, wait for a task of their own.
  if (hasSource || LowerType(script) == "module") {
    QueueTask(document, "script", script, [script] {
      if (script->nodeDocument && script->nodeDocument->realm) RunScript(*script->nodeDocument->realm, script->nodeDocument, script);
    });
  } else {
    RunScript(*document->realm, document, script);
  }
}

// window[0], window[1]: the windows of the frames are properties of the window that has them, which the window's script
// puts and takes away as the frames come and go.
void SyncFrames(dom::Document* document) {
  if (!document || !document->context) return;
  Context& ctx = *document->context;
  Object* holder = dom::RealmHolder(ctx);
  Value sync = holder ? qe::Get(ctx, qe::FromObject(holder), "syncFrames") : qe::Undefined();
  if (qe::IsCallable(sync)) qe::Call(ctx, sync, qe::Undefined());
  if (qe::HasException(ctx)) ctx.clear_exception();
}

// ---- Linked style sheets ----

namespace {

bool HasToken(const std::string& list, std::string_view wanted) {
  size_t i = 0;
  while (i < list.size()) {
    while (i < list.size() && std::isspace(static_cast<unsigned char>(list[i]))) ++i;
    size_t j = i;
    while (j < list.size() && !std::isspace(static_cast<unsigned char>(list[j]))) ++j;
    if (j > i) {
      std::string token = list.substr(i, j - i);
      for (char& c : token) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (token == wanted) return true;
    }
    i = j;
  }
  return false;
}

// <link rel=preload|modulepreload>: what it names starts to come, and load or error follows when it is here. A page may hold back what it shows until then
// (React does for the style sheets of the page it is going to), so one that is never fired leaves that page unseen.
void UpdatePreload(dom::Element* link, bool module) {
  dom::Document* document = link->nodeDocument;
  const dom::Attr* href = link->FindAttribute("", "href");
  if (!href || href->value.empty()) return;
  std::string as = "module";
  if (!module) {
    const dom::Attr* given = link->FindAttribute("", "as");
    as = given ? given->value : "";
    for (char& c : as) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  const std::string address = Resolve(href->value, BaseOf(document));
  if (address.empty()) return;
  auto keep = std::make_shared<qe::Persistent>(*document->context, qe::FromObject(link));
  g_environment->PreloadResource(address, as, [document, link, keep](bool ok) {
    QueueTask(document, "link preload", link, [link, ok] { FireEvent(*link->nodeDocument->context, link, ok ? "load" : "error"); });
  });
}

// "update a style block" for a link element: the sheet at its href, loaded now (the loader answers at once) and its imports
// with it; load or error follows as a task.
void UpdateLink(dom::Element* link) {
  if (link->X().styleSheet) {
    static_cast<css::CssStyleSheet*>(link->X().styleSheet)->ownerNode = nullptr;
    css::NoteStyleChange();  // (the sheet it had is gone)
  }
  if (link->extras) link->extras->styleSheet = nullptr;
  dom::NoteSheetOwnersChanged();
  dom::Document* document = link->nodeDocument;
  if (!document || !document->context || !g_environment) return;
  dom::Node* root = dom::ShadowIncludingRoot(link);
  if (!root || !root->IsDocument()) return;
  const dom::Attr* rel = link->FindAttribute("", "rel");
  const dom::Attr* href = link->FindAttribute("", "href");
  if (rel && !HasToken(rel->value, "stylesheet") && (HasToken(rel->value, "preload") || HasToken(rel->value, "modulepreload"))) {
    UpdatePreload(link, HasToken(rel->value, "modulepreload"));
    return;
  }
  if (!rel || !HasToken(rel->value, "stylesheet") || !href || href->value.empty()) return;
  if (link->FindAttribute("", "disabled")) return;  // not fetched until it is enabled
  if (const dom::Attr* type = link->FindAttribute("", "type")) {
    std::string lower = type->value;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!lower.empty() && lower != "text/css") return;
  }
  const std::string address = Resolve(href->value, BaseOf(document));
  const std::optional<url::Url> parsed = url::Parse(address);
  if (!parsed) {
    const bool counted = DelayLoad(document);
    QueueTask(document, "link error", link, [link, document, counted] {
      FireEvent(*link->nodeDocument->context, link, "error");
      if (counted) ResumeLoad(document);
    });
    return;
  }
  const std::optional<std::string> text = LoadSheetResource(address);
  if (!text) {
    const bool counted = DelayLoad(document);
    QueueTask(document, "link error", link, [link, document, counted] {
      FireEvent(*link->nodeDocument->context, link, "error");
      if (counted) ResumeLoad(document);
    });
    return;
  }
  Context& ctx = *document->context;
  css::CssStyleSheet* sheet = css::NewLinkedSheet(ctx, link, address, *text);
  css::ProcessImports(ctx, sheet, [](const std::string& url) { return LoadSheetResource(url); });
  // An alternate style sheet with a title is off until it is chosen.
  if (HasToken(rel->value, "alternate") && sheet->hasTitle && !link->X().linkExplicitlyEnabled) sheet->disabled = true;
  if (sheet->hasTitle && !sheet->disabled && !document->hasPreferredSheetSet) {
    document->hasPreferredSheetSet = true;
    document->preferredSheetSet = sheet->title;
  }
  link->MakeX().styleSheet = sheet;
  dom::NoteSheetOwnersChanged();
  link->NoteWrite();
  css::NoteSheetAttached(sheet);
  const bool counted = DelayLoad(document);
  QueueTask(document, "link load", link, [link, sheet, document, counted] {
    if (link->X().styleSheet == sheet) FireEvent(*link->nodeDocument->context, link, "load");  // not if it went away meanwhile
    if (counted) ResumeLoad(document);
  });
}

// "update a style block" for a style element: its text parsed, its imports loaded, then load follows as a task.
void UpdateStyle(dom::Element* style) {
  dom::Document* document = style->nodeDocument;
  Context& ctx = *document->context;
  css::UpdateStyleElement(ctx, style);
  if (!style->X().styleSheet || !g_environment) return;
  css::CssStyleSheet* sheet = static_cast<css::CssStyleSheet*>(style->X().styleSheet);
  bool imports = false;
  for (const css::CssRule* rule : sheet->rules) imports = imports || rule->kind == css::RuleKind::Import;
  if (imports) {
    css::ProcessImports(ctx, sheet, [](const std::string& url) { return LoadSheetResource(url); });
    css::NoteStyleChange();
  }
  const bool counted = DelayLoad(document);
  QueueTask(document, "style load", style, [style, sheet, document, counted] {
    if (style->X().styleSheet == sheet) FireEvent(*style->nodeDocument->context, style, "load");
    if (counted) ResumeLoad(document);
  });
}

}  // namespace

void AfterInsert(dom::Node* node) {
  if (!node->IsElement() && !node->IsFragment()) return;
  dom::Node* root = dom::ShadowIncludingRoot(node);
  if (!root || !root->IsDocument()) return;
  Watched watched;
  WatchedIn(node, watched);
  for (dom::Element* style : watched.styles) {
    if (style->nodeDocument && style->nodeDocument->context) UpdateStyle(style);
  }
  for (dom::Element* link : watched.links) UpdateLink(link);
  for (dom::Element* meta : watched.metas) {
    const std::optional<std::string> equiv = dom::GetAttribute(meta, "http-equiv");
    const std::optional<std::string> content = dom::GetAttribute(meta, "content");
    std::string name = equiv ? *equiv : "";
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (equiv && content && name == "content-security-policy") csp::AddPolicy(static_cast<dom::Document*>(root), *content);
  }
  const std::vector<dom::Element*>& inserted = watched.iframes;
  if (!inserted.empty()) ++g_iframeChanges;
  for (dom::Element* iframe : inserted) CreateContext(iframe);
  if (!inserted.empty()) SyncFrames(static_cast<dom::Document*>(root));
  for (dom::Element* script : watched.scripts) PrepareScript(script);
}

void AfterRemove(dom::Node* node, bool) {
  FocusAfterRemove(node);
  if (!node->IsElement()) return;
  dom::Document* document = node->nodeDocument;
  Watched watched;
  WatchedIn(node, watched);
  for (dom::Element* style : watched.styles) {
    if (style->extras) style->extras->styleOpenInParser = false;  // (out of the document, it is no parser's to finish)
    if (style->nodeDocument && style->nodeDocument->context) UpdateStyle(style);
  }
  for (dom::Element* link : watched.links) {
    if (link->X().styleSheet) static_cast<css::CssStyleSheet*>(link->X().styleSheet)->ownerNode = nullptr;
    if (link->extras) link->extras->styleSheet = nullptr;
    dom::NoteSheetOwnersChanged();
    css::NoteStyleChange();
  }
  const std::vector<dom::Element*>& removed = watched.iframes;
  if (!removed.empty()) ++g_iframeChanges;
  for (dom::Element* iframe : removed) DiscardContext(iframe);
  if (!removed.empty()) SyncFrames(document);
}

// An on<event> content attribute is a handler, which the window script compiles: (element, name, value or null).
void ContentHandlerChanged(dom::Element* element, const std::string& name) {
  if (!element->IsHtml() || !element->nodeDocument || !element->nodeDocument->context) return;
  Context& ctx = *element->nodeDocument->context;
  Object* holder = dom::RealmHolder(ctx);
  if (!holder) return;
  Value compile = qe::Get(ctx, qe::FromObject(holder), "contentHandler");
  if (!qe::IsCallable(compile)) return;
  const std::optional<std::string> value = dom::GetAttribute(element, name);
  Value arguments[] = {qe::FromObject(element), qe::FromWtf8(ctx, name), value ? qe::FromWtf8(ctx, *value) : qe::Null()};
  qe::Call(ctx, compile, qe::Undefined(), qe::Args(arguments, 3));
  if (qe::HasException(ctx)) ctx.clear_exception();
}

// A tree adopted from another document (a clone of what is in a template): its on<event> attributes are handlers of this document's window now.
void TreeAdopted(dom::Node* root) {
  const std::function<void(dom::Node*)> visit = [&](dom::Node* node) {
    if (node->IsElement()) {
      dom::Element* element = static_cast<dom::Element*>(node);
      // (The names first: a handler that is compiled may change the attributes.)
      std::vector<std::string> names;
      for (const dom::Attr* attribute : element->attributes) {
        if (attribute->namespaceUri.empty() && attribute->localName.str().size() > 2 && attribute->localName.str().starts_with("on")) names.push_back(attribute->localName);
      }
      for (const std::string& name : names) ContentHandlerChanged(element, name);
    }
    for (dom::Node* child = node->firstChild; child; child = child->nextSibling) visit(child);
  };
  visit(root);
}

void AttributeChanged(dom::Element* element, const std::string& name) {
  if (name.size() > 2 && name.starts_with("on")) ContentHandlerChanged(element, name);
  if (name == "style") css::StyleAttributeChanged(element);
  if (element->IsHtml("link") && (name == "href" || name == "rel" || name == "media" || name == "type" || name == "title" || name == "disabled")) {
    if (name == "disabled" && !element->FindAttribute("", "disabled")) element->MakeX().linkExplicitlyEnabled = true;
    if (name == "media" || name == "title") {
      if (css::CssStyleSheet* sheet = static_cast<css::CssStyleSheet*>(element->X().styleSheet)) {
        if (name == "media") sheet->media->SetText(element->FindAttribute("", "media") ? element->FindAttribute("", "media")->value : "");
        css::NoteStyleChange();
        return;
      }
    }
    dom::Node* root = dom::ShadowIncludingRoot(element);
    if (root && root->IsDocument()) UpdateLink(element);
  }
  if (element->IsHtml("style") && (name == "media" || name == "type" || name == "title") && element->nodeDocument && element->nodeDocument->context) {
    UpdateStyle(element);
  }
  if (!IsIframe(element) || (name != "src" && name != "srcdoc")) return;
  dom::Node* root = dom::ShadowIncludingRoot(element);
  if (!root || !root->IsDocument() || (!element->X().contentDocument && !element->X().frameBlankPending)) return;
  StartLoad(element);
}

// The task that loads what the iframe asks for.
void RunFrameLoad(dom::Element* iframe, uint64_t load) {
  if (!iframe || !g_environment) return;
  if (load != iframe->X().frameLoad || (!iframe->X().contentDocument && !iframe->X().frameBlankPending)) {
    // Not the load that counts any more: the count it was in goes down all the same.
    FrameFinished(iframe, false);
    return;
  }
  dom::Document* parent = iframe->nodeDocument;
  std::string markup, blobType;
  std::string address = "about:blank";
  bool navigate = false;
  std::string referrerSource = DocumentBaseUrl(parent), referrerPolicy;
  if (const dom::Attr* own = iframe->FindAttribute("", "referrerpolicy")) referrerPolicy = LowerEarly(own->value);
  if (referrerPolicy.empty()) referrerPolicy = DocumentReferrerPolicy(parent);
  const auto pendingNav = PendingFrameNavigations().find(iframe);
  if (pendingNav != PendingFrameNavigations().end()) {
    // A script sent the frame's document elsewhere (its location, a form): the address, and the request that goes with it.
    FrameEnvironment::NavigationRequest request = std::move(pendingNav->second);
    PendingFrameNavigations().erase(pendingNav);
    address = request.url;
    referrerSource = request.referrer;
    referrerPolicy = request.referrerPolicy;
    navigate = true;
    if (address.starts_with("about:")) {
      markup = "";
    } else if (address.starts_with("blob:")) {
      if (auto blob = web::LookupBlobUrl(address)) {
        markup = *blob->data;
        blobType = blob->type;
      }
    } else if (std::optional<std::string> loaded = g_environment->LoadNavigationRequest(request)) {
      markup = std::move(*loaded);
      address = g_environment->NavigatedUrl(request.url);
    }
  } else if (const dom::Attr* srcdoc = iframe->FindAttribute("", "srcdoc")) {
    markup = srcdoc->value;
    address = "about:srcdoc";
    navigate = true;
  } else if (const dom::Attr* src = iframe->FindAttribute("", "src"); src && !src->value.empty()) {
    const std::string resolved = Resolve(src->value, BaseOf(parent));
    if (resolved != "about:blank" && !resolved.starts_with("javascript:")) {
      address = resolved;
      navigate = true;
      if (resolved.starts_with("about:")) {
        markup = "";
      } else if (resolved.starts_with("blob:")) {
        if (auto blob = web::LookupBlobUrl(resolved)) {
          markup = *blob->data;
          blobType = blob->type;
        }
      } else if (std::optional<std::string> loaded = g_environment->LoadNavigation(resolved)) {
        markup = std::move(*loaded);
        address = g_environment->NavigatedUrl(resolved);
      }
    }
  }
  if (!navigate) {
    // About:blank, which is already there.
    FrameFinished(iframe, true);
    return;
  }
  std::optional<FrameContext> context = MakeContext(iframe, address, iframe->X().contentWindow);
  if (!context) {
    FrameFinished(iframe, true);
    return;
  }
  if (address.starts_with("about:")) {
    context->document->referrer = referrerSource;
  } else if (const std::optional<url::Url> from = url::Parse(referrerSource), to = url::Parse(address); from && to) {
    context->document->referrer = net::RefererFor(referrerPolicy, *from, *to).value_or(std::string());
  }
  Adopt(iframe, *context);
  LoadPage(*context->realm, context->document, markup,
           address.starts_with("about:") ? "text/html" : address.starts_with("blob:") ? (blobType.empty() ? "text/html" : blobType) : g_environment->ContentType(address));
}

}  // namespace

namespace {
std::string g_nextNavigationPolicy;
}

std::string ReferrerForNavigation(const dom::Document* document, const dom::Element* element, const std::string& target) {
  std::string policy;
  if (element) {
    if (const dom::Attr* rel = element->FindAttribute("", "rel")) {
      std::istringstream words(LowerEarly(rel->value));
      for (std::string word; words >> word;) {
        if (word == "noreferrer") return std::string();
      }
    }
    if (const dom::Attr* own = element->FindAttribute("", "referrerpolicy")) policy = LowerEarly(own->value);
  }
  const std::optional<url::Url> page = document ? url::Parse(document->url) : std::nullopt, to = url::Parse(target);
  if (!page || !to) return std::string();
  const auto text = net::RefererFor(policy.empty() ? DocumentReferrerPolicy(document) : policy, *page, *to);
  return text ? *text : std::string();
}
void SetNextNavigationPolicy(const std::string& policy) { g_nextNavigationPolicy = policy; }

void RequestNavigation(dom::Document* document, const std::string& url, bool replace, const std::string& method, const std::string& body, const std::string& contentType) {
  if (!g_environment || !document) return;
  const std::string chosen = std::move(g_nextNavigationPolicy);
  g_nextNavigationPolicy.clear();
  if (!document->frameElement) {
    // (What the page says of itself: its address, and its policy, which a link's own overrides.)
    std::string referrer;
    const std::optional<url::Url> page = url::Parse(document->url), target = url::Parse(url);
    if (page && target) {
      if (const auto text = net::RefererFor(chosen.empty() ? DocumentReferrerPolicy(document) : chosen, *page, *target)) referrer = *text;
    }
    g_environment->NavigationReferrer(document, referrer);
    g_environment->Navigate(document, url, replace, method, body, contentType);
    return;
  }
  // A frame's own document goes elsewhere: the frame loads it as it loads its src, asking for the request that was made.
  dom::Element* iframe = document->frameElement;
  if (iframe->X().contentDocument != document) return;
  FrameEnvironment::NavigationRequest request;
  request.url = url;
  request.method = method.empty() ? "GET" : method;
  request.body = body;
  request.contentType = contentType;
  request.referrer = document->url;
  request.referrerPolicy = DocumentReferrerPolicy(document);
  PendingFrameNavigations()[iframe] = std::move(request);
  StartLoad(iframe);
}

void NoteHistoryChanged(dom::Document* document, int what, int delta, const std::string& url, const std::string& state) {
  if (g_environment) g_environment->HistoryChanged(document, what, delta, url, state);
}

std::string LoadedHistoryState(dom::Document* document) { return g_environment ? g_environment->HistoryState(document) : std::string(); }

void RequestReload(dom::Document* document) {
  if (!g_environment || !document) return;
  if (!document->frameElement) g_environment->Reload(document, document->url);
  else RequestNavigation(document, document->url, true);
}

FrameEnvironment* CurrentFrameEnvironment() { return g_environment; }

void SetFrameEnvironment(FrameEnvironment* environment) {
  g_environment = environment;
  dom::SetDocumentBaseUriProvider(&DocumentBaseUrl);
  css::SetSheetLoader([](const std::string& url) { return LoadSheetResource(url); });
  css::SetFontLoader([](const std::string& url) { return LoadFontResource(url); });
  css::SetFontPendingProbe([](const std::string& url, std::function<void()> arrived) { return g_environment && g_environment->FontPending(url, std::move(arrived)); });
}

void RunInRealm(Quanta::Embed::Realm& realm, const std::function<void()>& work) { RunAs(realm, work); }

namespace {

std::string LowerCopy(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 0x20) : c;
  return out;
}

// The charset a page says it is in: the Content-Type's, or a meta in the first bytes.
std::string DeclaredCharset(std::string_view contentType, std::string_view markup) {
  const std::string type = LowerCopy(contentType);
  size_t at = type.find("charset=");
  std::string source = type;
  if (at == std::string::npos) {
    source = LowerCopy(markup.substr(0, 2048));
    at = source.find("charset=");
  }
  if (at == std::string::npos) return "";
  at += 8;
  while (at < source.size() && (source[at] == '"' || source[at] == '\'' || source[at] == ' ')) ++at;
  size_t end = at;
  while (end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '-' || source[end] == '_' || source[end] == '.' || source[end] == ':')) ++end;
  return source.substr(at, end - at);
}

void AppendUtf8Point(std::string& out, char32_t cp) {
  if (cp < 0x80) out.push_back(static_cast<char>(cp));
  else if (cp < 0x800) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
  else { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
}

// A page in one of the single-byte Western and Turkish charsets, made UTF-8 (the parser reads UTF-8).
std::string TranscodeLegacy(const std::string& markup, std::string_view contentType) {
  const std::string charset = DeclaredCharset(contentType, markup);
  const bool turkish = charset == "iso-8859-9" || charset == "windows-1254" || charset == "latin5" || charset == "iso8859-9" || charset == "cp1254";
  const bool western = charset == "iso-8859-1" || charset == "windows-1252" || charset == "latin1" || charset == "cp1252" || charset == "iso-8859-15" || charset == "iso8859-1";
  if (!turkish && !western) return markup;
  static const char32_t kHigh1252[32] = {0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
                                         0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};
  std::string out;
  out.reserve(markup.size() + markup.size() / 8);
  for (unsigned char b : markup) {
    char32_t cp = b;
    if (b >= 0x80 && b < 0xA0 && charset != "iso-8859-1" && charset != "iso-8859-9" && charset != "latin1" && charset != "iso8859-1") cp = kHigh1252[b - 0x80];
    if (turkish) {
      switch (b) {
        case 0xD0: cp = 0x011E; break;
        case 0xDD: cp = 0x0130; break;
        case 0xDE: cp = 0x015E; break;
        case 0xF0: cp = 0x011F; break;
        case 0xFD: cp = 0x0131; break;
        case 0xFE: cp = 0x015F; break;
        default: break;
      }
    }
    AppendUtf8Point(out, cp);
  }
  return out;
}

}  // namespace

bool LoadPage(Quanta::Embed::Realm& realm, dom::Document* document, std::string_view markup, std::string_view contentType) {
  bool ok = true;
  std::string type(contentType);
  // The parameters of a Content-Type are not the type.
  type = type.substr(0, type.find(';'));
  while (!type.empty() && type.back() == ' ') type.pop_back();
  const std::string text = TranscodeLegacy(std::string(markup), contentType);
  // The encoding the page says it is in (the header's, or a meta's), as its name: document.characterSet. One the standard knows not, or that is UTF-16 for a meta, is UTF-8.
  {
    const std::string label = DeclaredCharset(contentType, markup);
    const std::string name = label.empty() ? "" : EncodingNameOfLabel(label);
    if (!name.empty()) document->characterSet = (name == "UTF-16LE" || name == "UTF-16BE") && contentType.find("charset=") == std::string_view::npos ? "UTF-8" : name;
  }
  RunAs(realm, [&] { ok = LoadPageIn(realm, document, text, type); });
  return ok;
}

bool LoadPageStreaming(Quanta::Embed::Realm& realm, dom::Document* document, std::function<bool(std::string&)> next) {
  bool ok = true;
  document->characterSet = "UTF-8";
  RunAs(realm, [&] { ok = LoadPageIn(realm, document, std::string(), "text/html", &next); });
  return ok;
}

namespace {

// DOMContentLoaded or load, as the browser's own event, and what its listeners queued after it.
void FirePage(Quanta::Embed::Realm& realm, const char* type) {
  RunAs(realm, [&] {
    Context& ctx = realm.GetContext();
    Object* holder = dom::RealmHolder(ctx);
    if (!holder) return;
    Value fire = qe::Get(ctx, qe::FromObject(holder), "firePage");
    if (!qe::IsCallable(fire)) return;
    Value argument = qe::FromUtf8(ctx, type);
    qe::Call(ctx, fire, qe::Undefined(), qe::Args(&argument, 1));
    if (qe::HasException(ctx)) ctx.clear_exception();
  });
  realm.Evaluate("", "page");
}

// The end of parsing: the document is interactive, DOMContentLoaded, and load once the frames in it have loaded.
void CompleteLoad(Quanta::Embed::Realm& realm, dom::Document* document, bool notifyFrame) {
  document->readyState = "interactive";
  FirePage(realm, "DOMContentLoaded");
  // The autofocus candidate: the first element with the attribute takes the focus when nothing else has it (and a frame's, only if its page is the one in front).
  realm.Evaluate("{ const e = window === window.top ? document.querySelector('[autofocus]') : null; if (e && (!document.activeElement || document.activeElement === document.body || document.activeElement === document.documentElement)) e.focus(); }", "page");
  const auto finish = [&realm, document, notifyFrame] {
    document->readyState = "complete";
    FirePage(realm, "load");
    // The load of a frame is done when its page's is.
    if (notifyFrame) {
      if (dom::Element* iframe = document->frameElement; iframe && iframe->X().contentDocument == document) FrameFinished(iframe, true);
    }
  };
  if (document->pendingFrameLoads == 0) finish();
  else document->whenFramesLoaded = finish;
}

bool LoadPageIn(Quanta::Embed::Realm& realm, dom::Document* document, const std::string& markup, const std::string& contentType, const std::function<bool(std::string&)>* stream) {
  Context& ctx = realm.GetContext();
  document->readyState = "loading";
  bool ok = true;
  // (SOLAR_PRELOAD=file: a script that is run in each page before its own, for looking at what a page does.)
  if (const char* preload = std::getenv("SOLAR_PRELOAD")) {
    if (FILE* in = std::fopen(preload, "rb")) {
      std::string code;
      char chunk[4096];
      size_t n;
      while ((n = std::fread(chunk, 1, sizeof chunk, in)) > 0) code.append(chunk, n);
      std::fclose(in);
      realm.Evaluate(code, "preload.js");
    }
  }
  // Module scripts (and classic ones that defer) the parser meets wait until it is done, in order, unless they are async.
  std::vector<dom::Element*> deferred;
  Quanta::Embed::ValueList keep;
  const auto run = [&](dom::Element* script) {
    script->MakeX().scriptStarted = true;
    // A module waits for the end of parsing unless it is async; so does a classic script from a file that says defer.
    const bool module = LowerType(script) == "module";
    // (an async script from a file runs when it has arrived, which for a parser that does not pause is after the page is
    // made: before the body is there, it would find none)
    const bool deferredClassic = !module && script->FindAttribute("", "src") && (script->FindAttribute("", "defer") || script->FindAttribute("", "async"));
    if ((module && !script->FindAttribute("", "async")) || deferredClassic) {
      deferred.push_back(script);
      keep.Append(qe::FromObject(script));
      return;
    }
    if (!RunScript(realm, document, script)) ok = false;
  };
  if (contentType == "text/html") {
    if (stream) ParseDocumentStreaming(ctx, document, *stream, ScriptingMode::Normal, run);
    else ParseDocument(ctx, document, markup, ScriptingMode::Normal, nullptr, run);
  } else {
    // An XML document: a page of its own kind of parser, which stops at the first thing wrong.
    document->isHtml = false;
    document->contentType = contentType;
    const XmlResult result = ParseXmlDocument(ctx, document, markup, run);
    if (!result.ok) {
      while (document->firstChild) dom::RemoveUnchecked(document->firstChild);
      dom::Element* error = dom::NewElement(ctx, document, "parsererror", "http://www.mozilla.org/newlayout/xml/parsererror.xml");
      dom::AppendChild(error, dom::NewText(ctx, document, result.error));
      dom::AppendChild(document, error);
    }
  }
  // Parsing is over: the page is interactive while the scripts that waited run.
  document->readyState = "interactive";
  for (dom::Element* script : deferred) {
    if (!RunScript(realm, document, script)) ok = false;
  }
  CompleteLoad(realm, document, true);
  return ok;
}

}  // namespace

// The text of a style element changed: its sheet is made again.
void ChildrenChanged(dom::Node* parent) {
  dom::Element* element = dom::AsElement(parent);
  if (element && element->IsHtml("style") && !element->X().styleOpenInParser && element->nodeDocument && element->nodeDocument->context) UpdateStyle(element);
}

void InstallFrameHooks() {
  dom::TreeHooks hooks;
  hooks.afterInsert = AfterInsert;
  hooks.afterRemove = AfterRemove;
  hooks.attributeChanged = AttributeChanged;
  hooks.childrenChanged = ChildrenChanged;
  dom::SetTreeHooks(hooks);
  dom::g_adopted = &TreeAdopted;
}

// ---- document.open, write and close ----

namespace {

struct ScriptParser {
  std::unique_ptr<TreeBuilder> builder;
};

// "document open": the document is emptied and a parser is made for what is written to it, which has no end until
// close().
void OpenDocument(dom::Document* document) {
  document->scriptParser.reset();
  // The listeners and handlers of the document, of what is in it and of its window are erased.
  for (dom::Node* node = document; node; node = node->NextInTree(document)) {
    node->ClearEvents();
    if (dom::Element* element = dom::AsElement(node); element && element->Shadow()) {
      for (dom::Node* inner = element->Shadow(); inner; inner = inner->NextInTree(element->Shadow())) {
        inner->ClearEvents();
      }
    }
  }
  if (document->window) {
    document->window->ClearEvents();
  }
  if (document->context) {
    Context& ctx = *document->context;
    for (const char* helper : {"eraseWindowHandlers", "eraseElementHandlers"}) {
      Object* holder = dom::RealmHolder(ctx);
      Value erase = holder ? qe::Get(ctx, qe::FromObject(holder), helper) : qe::Undefined();
      if (qe::IsCallable(erase)) qe::Call(ctx, erase, qe::Undefined());
      if (qe::HasException(ctx)) ctx.clear_exception();
    }
  }
  while (document->firstChild) dom::RemoveUnchecked(document->firstChild);
  document->readyState = "loading";
  auto parser = std::make_shared<ScriptParser>();
  parser->builder = std::make_unique<TreeBuilder>(*document->context, document, "", ScriptingMode::Normal);
  parser->builder->SetStreaming();
  if (document->realm) {
    Quanta::Embed::Realm* realm = document->realm;
    parser->builder->SetScriptHandler([realm, document](dom::Element* script) {
      script->MakeX().scriptStarted = true;
      RunScript(*realm, document, script);
    });
  }
  parser->builder->Run();
  document->scriptParser = parser;
}

dom::Document* DocumentForMarkup(Context& ctx, const Value& t, const char* member) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self) return nullptr;
  if (!self->isHtml) {
    dom::Throw(ctx, {"InvalidStateError", std::string("Failed to execute '") + member + "' on 'Document': This method is not supported for XML documents."});
    return nullptr;
  }
  if (self->throwOnDynamicMarkup > 0) {
    dom::Throw(ctx, {"InvalidStateError", std::string("Failed to execute '") + member + "' on 'Document': Custom element constructors and reactions cannot call it."});
    return nullptr;
  }
  return self;
}

Value DocumentOpen(Context& ctx, Value t, qe::Args args, Value) {
  dom::Document* self = DocumentForMarkup(ctx, t, "open");
  if (!self) return qe::Undefined();
  // open(url, name, features) is window.open.
  if (args.size() >= 3) return qe::Null();
  // A script the parser is running does not get to start over.
  if (self->parserInsert) return qe::FromObject(self);
  OpenDocument(self);
  return qe::FromObject(self);
}

Value Write(Context& ctx, Value t, qe::Args args, bool newline, const char* member) {
  dom::Document* self = DocumentForMarkup(ctx, t, member);
  if (!self) return qe::Undefined();
  std::string text;
  for (const Value& arg : args) {
    text += qe::ToWtf8(ctx, arg);
    if (qe::HasException(ctx)) return qe::Undefined();
  }
  if (newline) text += "\n";
  if (self->parserInsert) {
    self->parserInsert(text);
    return qe::Undefined();
  }
  if (!self->scriptParser) OpenDocument(self);
  // (Held for the run: a script the run starts may close the document, which lets the parser go while this run is still in it.)
  std::shared_ptr<void> keep = self->scriptParser;
  ScriptParser* parser = static_cast<ScriptParser*>(keep.get());
  parser->builder->Append(text);
  parser->builder->Run();
  return qe::Undefined();
}

Value DocumentWrite(Context& ctx, Value t, qe::Args args, Value) { return Write(ctx, t, args, false, "write"); }
Value DocumentWriteln(Context& ctx, Value t, qe::Args args, Value) { return Write(ctx, t, args, true, "writeln"); }

Value DocumentClose(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = DocumentForMarkup(ctx, t, "close");
  if (!self || !self->scriptParser) return qe::Undefined();
  std::shared_ptr<void> keep = self->scriptParser;
  ScriptParser* parser = static_cast<ScriptParser*>(keep.get());
  parser->builder->Close();
  parser->builder->Run();
  self->scriptParser.reset();
  if (self->realm) CompleteLoad(*self->realm, self, false);
  return qe::Undefined();
}

}  // namespace

// ---- What window gets of its frames ----

namespace {

dom::Document* DocumentOfRealm(Context& ctx) { return dom::AssociatedDocument(ctx); }

// The windows of the iframes of a document, in tree order.
std::vector<Object*> ChildWindows(dom::Document* document) {
  std::vector<Object*> windows;
  if (!document) return windows;
  // (The kept list: window.length and window[i] asked for a walk of the whole page each time.)
  for (dom::Element* iframe : IframesOfDocument(document)) {
    EnsureFrameDocument(iframe);
    if (iframe->X().contentWindow) windows.push_back(iframe->X().contentWindow);
  }
  return windows;
}

// (Declared in Frames.h; IframesIn is of this file.)
dom::Document* MoverIn(dom::Document* document, uint32_t mover, int depth) {
  if (!document || depth > 8) return nullptr;
  for (dom::Element* iframe : IframesOfDocument(document)) {
    dom::Document* inner = iframe->X().contentDocument;
    if (!inner || inner->frameElement != iframe) continue;
    if (inner->historyMover == mover) return inner;
    if (dom::Document* found = MoverIn(inner, mover, depth + 1)) return found;
  }
  return nullptr;
}

// __solarParent(): the window this one is in, or null.
Value ParentWindow(Context& ctx, Value, qe::Args, Value) {
  dom::Document* document = DocumentOfRealm(ctx);
  dom::Element* iframe = document ? document->frameElement : nullptr;
  if (!iframe || iframe->X().contentDocument != document || !iframe->nodeDocument || !iframe->nodeDocument->globalObject) return qe::Null();
  return qe::FromObject(iframe->nodeDocument->globalObject);
}

Value FrameElement(Context& ctx, Value, qe::Args, Value) {
  dom::Document* document = DocumentOfRealm(ctx);
  dom::Element* iframe = document ? document->frameElement : nullptr;
  if (!iframe || iframe->X().contentDocument != document) return qe::Null();
  // (Only the same origin is given the element: it is a way into the parent's document.)
  if (!iframe->nodeDocument || OriginOfDocument(iframe->nodeDocument) != OriginOfDocument(document)) return qe::Null();
  return qe::FromObject(iframe);
}

// __solarNested(): whether this document is made for a frame (it is, from the moment it exists, though it is in its parent only once loaded).
Value IsNested(Context& ctx, Value, qe::Args, Value) {
  dom::Document* document = DocumentOfRealm(ctx);
  return qe::FromBool(document && document->frameElement);
}

// __solarLoadText(url): what the program's loader has at the address, as text, or nothing.
Value LoadText(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty() || !g_environment) return qe::Undefined();
  const std::string address = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  if (address.starts_with("blob:")) {
    if (auto blob = web::LookupBlobUrl(address)) return qe::FromWtf8(ctx, *blob->data);
    return qe::Undefined();
  }
  const std::optional<std::string> text = g_environment->Load(address);
  return text ? qe::FromWtf8(ctx, *text) : qe::Undefined();
}

Value ContentTypeOf(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty() || !g_environment) return qe::FromUtf8(ctx, "text/plain");
  const std::string address = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  if (address.starts_with("blob:")) {
    if (auto blob = web::LookupBlobUrl(address)) return qe::FromWtf8(ctx, blob->type);
  }
  return qe::FromWtf8(ctx, g_environment->ContentType(address));
}

// (A frame whose initial about:blank window is still to be made counts as one: it is made when it is asked for by its index, not to count it.)
Value ChildCount(Context& ctx, Value, qe::Args, Value) { return qe::FromUint32(ChildWindowCount(DocumentOfRealm(ctx))); }

Value ChildWindow(Context& ctx, Value, qe::Args args, Value) {
  Object* window = ChildWindowAt(DocumentOfRealm(ctx), args.empty() ? 0 : qe::ToUint32(ctx, args[0]));
  return window ? qe::FromObject(window) : qe::Undefined();
}

// The iframe element members: the document and window of the context, and the attributes it is made from.
dom::Element* ThisIframe(Context& ctx, const Value& t) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (self && !self->IsHtml("iframe")) {
    qe::ThrowTypeError(ctx, "Illegal invocation");
    return nullptr;
  }
  return self;
}

Value GetContentDocument(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  EnsureFrameDocument(self);
  return self ? (self->X().contentDocument ? qe::FromObject(self->X().contentDocument) : qe::Null()) : qe::Undefined();
}

Value GetContentWindow(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  EnsureFrameDocument(self);
  return self ? (self->X().contentWindow ? qe::FromObject(self->X().contentWindow) : qe::Null()) : qe::Undefined();
}

// src: an address, so it reads back made absolute against the document it is in.
Value GetSrc(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  if (!self) return qe::Undefined();
  const std::optional<std::string> value = dom::GetAttribute(self, "src");
  if (!value) return qe::FromUtf8(ctx, "");
  return qe::FromWtf8(ctx, self->nodeDocument ? Resolve(*value, BaseOf(self->nodeDocument)) : *value);
}

template <const char* Attribute>
Value GetString(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  return self ? qe::FromWtf8(ctx, dom::GetAttribute(self, Attribute).value_or("")) : qe::Undefined();
}

template <const char* Attribute>
Value SetString(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::SetAttribute(ctx, self, Attribute, std::move(text));
  return qe::Undefined();
}

template <const char* Attribute>
Value GetFlag(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  return self ? qe::FromBool(dom::GetAttribute(self, Attribute).has_value()) : qe::Undefined();
}

template <const char* Attribute>
Value SetFlag(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = ThisIframe(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  if (args[0].to_boolean()) dom::SetAttribute(ctx, self, Attribute, "");
  else dom::RemoveAttribute(self, Attribute);
  return qe::Undefined();
}

constexpr char kSrc[] = "src";
constexpr char kSrcdoc[] = "srcdoc";
constexpr char kName[] = "name";
constexpr char kAllow[] = "allow";
constexpr char kWidth[] = "width";
constexpr char kHeight[] = "height";
constexpr char kLoading[] = "loading";
constexpr char kReferrerPolicy[] = "referrerpolicy";
constexpr char kAllowFullscreen[] = "allowfullscreen";

}  // namespace

void DefineDocumentWriting(Context& ctx) {
  Object* document = dom::InterfacePrototype(ctx, dom::Interface::Document);
  qe::DefineMethod(document, "open", dom::Reactions<DocumentOpen>, 0);
  qe::DefineMethod(document, "write", dom::Reactions<DocumentWrite>, 1);
  qe::DefineMethod(document, "writeln", dom::Reactions<DocumentWriteln>, 1);
  qe::DefineMethod(document, "close", dom::Reactions<DocumentClose>, 0);
}

// ---- window.postMessage ----

namespace {

// The origin of a document, as it is serialized: that of the address it is made of, which for about:blank and
// about:srcdoc is the page it is in.
std::string OriginOf(const dom::Document* document) {
  const std::optional<url::Url> address = url::Parse(DocumentBaseUrl(document));
  return address ? url::SerializeOrigin(*address) : "null";
}

// postMessage(message, targetOrigin, transfer) and postMessage(message, { targetOrigin, transfer }): `ctx` is the
// context of whoever calls, which is the window the message comes from.
Value PostMessage(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) {
    qe::ThrowTypeError(ctx, "Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.");
    return qe::Undefined();
  }
  dom::Document* target = dom::AssociatedDocument(ctx);  // of the realm the function is of: the window it was called on
  qe::Realm* callerRealm = qe::Realm::FromContext(ctx);
  dom::Document* caller = nullptr;
  if (callerRealm) callerRealm->Run([&] { caller = dom::AssociatedDocument(callerRealm->GetContext()); });
  std::string targetOrigin = "/";
  qe::SerializeOptions options;
  qe::ValueList keep;
  const auto readList = [&](Value list) {
    if (qe::IsUndefined(list)) return true;
    if (!qe::IsObject(list)) {
      qe::ThrowTypeError(ctx, "Failed to execute 'postMessage' on 'Window': The provided value cannot be converted to a sequence.");
      return false;
    }
    Value array = qe::Call(ctx, qe::Get(ctx, qe::Get(ctx, qe::FromObject(ctx.get_global_object()), "Array"), "from"), qe::Undefined(), qe::Args(&list, 1));
    if (qe::HasException(ctx)) return false;
    const uint32_t length = qe::ToUint32(ctx, qe::Get(ctx, array, "length"));
    for (uint32_t i = 0; i < length; ++i) {
      Value item = qe::GetIndex(ctx, array, i);
      if (qe::HasException(ctx)) return false;
      keep.Append(item);
      options.transfer.push_back(item);
    }
    return true;
  };
  if (args.size() > 1 && qe::IsObject(args[1])) {
    // The overload with options.
    Value origin = qe::Get(ctx, args[1], "targetOrigin");
    if (qe::HasException(ctx)) return qe::Undefined();
    if (!qe::IsUndefined(origin)) targetOrigin = qe::ToWtf8(ctx, origin);
    if (qe::HasException(ctx)) return qe::Undefined();
    if (!readList(qe::Get(ctx, args[1], "transfer")) || qe::HasException(ctx)) return qe::Undefined();
  } else if (args.size() > 1 && !qe::IsUndefined(args[1])) {
    targetOrigin = qe::ToWtf8(ctx, args[1]);
    if (qe::HasException(ctx)) return qe::Undefined();
    if (args.size() > 2 && !readList(args[2])) return qe::Undefined();
  } else if (args.size() > 2 && !readList(args[2])) {
    return qe::Undefined();
  }
  // "*" is anyone, "/" is the origin of the sender, and anything else is an address whose origin is meant.
  std::optional<std::string> wanted;
  if (targetOrigin == "/") {
    wanted = caller ? OriginOf(caller) : std::string("null");
  } else if (targetOrigin != "*") {
    const std::optional<url::Url> parsed = url::Parse(targetOrigin);
    if (!parsed) {
      dom::Throw(ctx, {"SyntaxError", "Failed to execute 'postMessage' on 'Window': Invalid target origin '" + targetOrigin + "' in a call to 'postMessage'."});
      return qe::Undefined();
    }
    wanted = url::SerializeOrigin(*parsed);
  }
  auto data = std::make_shared<qe::SerializedData>();
  if (!qe::Serialize(ctx, args[0], options, *data)) return qe::Undefined();
  if (!target || !target->realm || !target->context) return qe::Undefined();
  // A message for another origin than the one asked for goes nowhere, and nobody is told.
  if (wanted && *wanted != OriginOf(target)) return qe::Undefined();
  const std::string origin = caller ? OriginOf(caller) : "null";
  std::shared_ptr<qe::Persistent> source;
  if (callerRealm) source = std::make_shared<qe::Persistent>(callerRealm->GetContext(), qe::FromObject(caller && caller->globalObject ? caller->globalObject : callerRealm->GetContext().get_global_object()));
  qe::Realm* realm = target->realm;
  realm->EnqueueTask("postMessage", [realm, target, data, origin, source] {
    Context& tctx = realm->GetContext();
    if (!target->window) return;
    Value message = qe::Deserialize(tctx, *data);
    qe::ValueList ports = web::PortsOf(tctx, *data);
    const bool failed = qe::HasException(tctx);
    if (failed) tctx.clear_exception();
    Value init = qe::NewObject(tctx);
    if (!failed) {
      qe::Set(tctx, init, "data", message);
      qe::Set(tctx, init, "origin", qe::FromWtf8(tctx, origin));
      if (source) qe::Set(tctx, init, "source", source->Get());
      Value portArray = qe::NewArray(tctx, {});
      for (size_t i = 0; i < ports.size(); ++i) qe::ArrayPush(tctx, portArray, ports[i]);
      qe::Set(tctx, init, "ports", portArray);
    }
    Value arguments[] = {qe::FromUtf8(tctx, failed ? "messageerror" : "message"), init};
    Value event = qe::Construct(tctx, qe::Get(tctx, qe::FromObject(tctx.get_global_object()), "MessageEvent"), qe::Args(arguments, 2));
    if (qe::HasException(tctx)) {
      tctx.clear_exception();
      return;
    }
    if (web::JsEvent* jsEvent = Quanta::DOMObject::Cast<web::JsEvent>(event)) {
      jsEvent->isTrusted = true;
      web::DispatchOn(tctx, target->window, jsEvent);
      if (qe::HasException(tctx)) web::ReportException(tctx);
    }
  });
  return qe::Undefined();
}

}  // namespace

void DefineFrameNatives(Context& ctx) {
  qe::DefineGlobalFunction(ctx, "postMessage", PostMessage, 1);
  qe::DefineGlobalFunction(ctx, "__solarParent", ParentWindow, 0);
  qe::DefineGlobalFunction(ctx, "__solarFrameElement", FrameElement, 0);
  qe::DefineGlobalFunction(ctx, "__solarNested", IsNested, 0);
  qe::DefineGlobalFunction(ctx, "__solarChildCount", ChildCount, 0);
  qe::DefineGlobalFunction(ctx, "__solarChildWindow", ChildWindow, 1);
  qe::DefineGlobalFunction(ctx, "__solarLoadText", LoadText, 1);
  qe::DefineGlobalFunction(ctx, "__solarContentTypeOf", ContentTypeOf, 1);
}

// HTMLScriptElement: the attributes, and text, which is the content.
Value GetScriptText(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  return self ? qe::FromWtf8(ctx, self->DescendantText()) : qe::Undefined();
}

Value SetScriptText(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  while (self->firstChild) dom::RemoveUnchecked(self->firstChild);
  if (!text.empty()) dom::AppendChild(self, dom::NewText(ctx, self->nodeDocument, std::move(text)));
  return qe::Undefined();
}

// "async": the attribute's, or the flag a script has that a page made, until the page sets it (then the attribute is what it says).
Value GetScriptAsync(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self) return qe::Undefined();
  return qe::FromBool(self->X().scriptForceAsync || self->FindAttribute("", "async") != nullptr);
}

Value SetScriptAsync(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  self->MakeX().scriptForceAsync = false;
  if (args[0].to_boolean()) dom::SetAttribute(ctx, self, "async", "");
  else dom::RemoveAttribute(self, "async");
  return qe::Undefined();
}

constexpr char kType[] = "type";
constexpr char kCharset[] = "charset";
constexpr char kAsync[] = "async";
constexpr char kDefer[] = "defer";
constexpr char kNoModule[] = "nomodule";
constexpr char kCrossOrigin[] = "crossorigin";
constexpr char kIntegrity[] = "integrity";
constexpr char kFetchPriority[] = "fetchpriority";

void DefineScriptMembers(Context&, Object* prototype) {
  qe::DefineAccessor(prototype, "src", reflect::GetUrl<kSrc>, dom::Reactions<reflect::SetString<kSrc>>);
  qe::DefineAccessor(prototype, "type", reflect::GetString<kType>, dom::Reactions<reflect::SetString<kType>>);
  qe::DefineAccessor(prototype, "charset", reflect::GetString<kCharset>, dom::Reactions<reflect::SetString<kCharset>>);
  qe::DefineAccessor(prototype, "async", GetScriptAsync, dom::Reactions<SetScriptAsync>);
  qe::DefineAccessor(prototype, "defer", reflect::GetFlag<kDefer>, dom::Reactions<reflect::SetFlag<kDefer>>);
  qe::DefineAccessor(prototype, "noModule", reflect::GetFlag<kNoModule>, dom::Reactions<reflect::SetFlag<kNoModule>>);
  qe::DefineAccessor(prototype, "integrity", reflect::GetString<kIntegrity>, dom::Reactions<reflect::SetString<kIntegrity>>);
  qe::DefineAccessor(prototype, "fetchPriority", reflect::GetString<kFetchPriority>, dom::Reactions<reflect::SetString<kFetchPriority>>);
  qe::DefineAccessor(prototype, "text", GetScriptText, dom::Reactions<SetScriptText>);
}

// HTMLStyleElement and HTMLLinkElement: the attributes, and disabled, which is the sheet's for a style element and the attribute's
// (with a state of its own) for a link.
constexpr char kMedia[] = "media";
constexpr char kHref[] = "href";
constexpr char kRel[] = "rel";
constexpr char kHreflang[] = "hreflang";
constexpr char kAs[] = "as";
constexpr char kImageSrcset[] = "imagesrcset";
constexpr char kImageSizes[] = "imagesizes";
constexpr char kReferrerPolicyAttribute[] = "referrerpolicy";
constexpr char kRev[] = "rev";
constexpr char kTarget[] = "target";
constexpr char kDisabledAttribute[] = "disabled";

Value GetStyleDisabled(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self) return qe::Undefined();
  const css::CssStyleSheet* sheet = static_cast<css::CssStyleSheet*>(self->X().styleSheet);
  return qe::FromBool(sheet && sheet->disabled);
}

Value SetStyleDisabled(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  if (css::CssStyleSheet* sheet = static_cast<css::CssStyleSheet*>(self->X().styleSheet)) {
    sheet->disabled = args[0].to_boolean();
    self->NoteWrite();
    css::NoteStyleChange();
  }
  return qe::Undefined();
}

Value GetLinkDisabled(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  return self ? qe::FromBool(self->FindAttribute("", "disabled") != nullptr) : qe::Undefined();
}

Value SetLinkDisabled(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = reflect::ThisHtml(ctx, t);
  if (!self || args.empty()) return qe::Undefined();
  if (args[0].to_boolean()) {
    dom::SetAttribute(ctx, self, "disabled", "");
  } else if (self->FindAttribute("", "disabled")) {
    // Taking it off is what enables an alternate sheet.
    self->MakeX().linkExplicitlyEnabled = true;
    dom::RemoveAttribute(self, "disabled");
  }
  return qe::Undefined();
}

void DefineStyleMembers(Context&, Object* prototype) {
  qe::DefineAccessor(prototype, "media", reflect::GetString<kMedia>, dom::Reactions<reflect::SetString<kMedia>>);
  qe::DefineAccessor(prototype, "type", reflect::GetString<kType>, dom::Reactions<reflect::SetString<kType>>);
  qe::DefineAccessor(prototype, "disabled", GetStyleDisabled, dom::Reactions<SetStyleDisabled>);
}

void DefineLinkMembers(Context&, Object* prototype) {
  qe::DefineAccessor(prototype, "href", reflect::GetUrl<kHref>, dom::Reactions<reflect::SetString<kHref>>);
  qe::DefineAccessor(prototype, "rel", reflect::GetString<kRel>, dom::Reactions<reflect::SetString<kRel>>);
  qe::DefineAccessor(prototype, "media", reflect::GetString<kMedia>, dom::Reactions<reflect::SetString<kMedia>>);
  qe::DefineAccessor(prototype, "hreflang", reflect::GetString<kHreflang>, dom::Reactions<reflect::SetString<kHreflang>>);
  qe::DefineAccessor(prototype, "type", reflect::GetString<kType>, dom::Reactions<reflect::SetString<kType>>);
  qe::DefineAccessor(prototype, "as", reflect::GetString<kAs>, dom::Reactions<reflect::SetString<kAs>>);
  qe::DefineAccessor(prototype, "charset", reflect::GetString<kCharset>, dom::Reactions<reflect::SetString<kCharset>>);
  qe::DefineAccessor(prototype, "rev", reflect::GetString<kRev>, dom::Reactions<reflect::SetString<kRev>>);
  qe::DefineAccessor(prototype, "target", reflect::GetString<kTarget>, dom::Reactions<reflect::SetString<kTarget>>);
  qe::DefineAccessor(prototype, "integrity", reflect::GetString<kIntegrity>, dom::Reactions<reflect::SetString<kIntegrity>>);
  qe::DefineAccessor(prototype, "imageSrcset", reflect::GetString<kImageSrcset>, dom::Reactions<reflect::SetString<kImageSrcset>>);
  qe::DefineAccessor(prototype, "imageSizes", reflect::GetString<kImageSizes>, dom::Reactions<reflect::SetString<kImageSizes>>);
  qe::DefineAccessor(prototype, "referrerPolicy", reflect::GetString<kReferrerPolicyAttribute>, dom::Reactions<reflect::SetString<kReferrerPolicyAttribute>>);
  qe::DefineAccessor(prototype, "fetchPriority", reflect::GetString<kFetchPriority>, dom::Reactions<reflect::SetString<kFetchPriority>>);
  qe::DefineAccessor(prototype, "disabled", GetLinkDisabled, dom::Reactions<SetLinkDisabled>);
}

void DefineIframeMembers(Context& ctx, Object* prototype) {
  qe::DefineAccessor(prototype, "contentDocument", GetContentDocument, nullptr);
  qe::DefineAccessor(prototype, "contentWindow", GetContentWindow, nullptr);
  qe::DefineAccessor(prototype, "src", GetSrc, dom::Reactions<SetString<kSrc>>);
  qe::DefineAccessor(prototype, "srcdoc", GetString<kSrcdoc>, dom::Reactions<SetString<kSrcdoc>>);
  qe::DefineAccessor(prototype, "name", GetString<kName>, dom::Reactions<SetString<kName>>);
  qe::DefineAccessor(prototype, "allow", GetString<kAllow>, dom::Reactions<SetString<kAllow>>);
  qe::DefineAccessor(prototype, "width", GetString<kWidth>, dom::Reactions<SetString<kWidth>>);
  qe::DefineAccessor(prototype, "height", GetString<kHeight>, dom::Reactions<SetString<kHeight>>);
  qe::DefineAccessor(prototype, "loading", GetString<kLoading>, dom::Reactions<SetString<kLoading>>);
  qe::DefineAccessor(prototype, "referrerPolicy", GetString<kReferrerPolicy>, dom::Reactions<SetString<kReferrerPolicy>>);
  qe::DefineAccessor(prototype, "allowFullscreen", GetFlag<kAllowFullscreen>, dom::Reactions<SetFlag<kAllowFullscreen>>);
}

std::string OriginOfDocument(const dom::Document* document) { return OriginOf(document); }
std::vector<Quanta::Object*> ChildWindowsOf(dom::Document* document) { return ChildWindows(document); }

uint32_t ChildWindowCount(dom::Document* document) {
  uint32_t count = 0;
  if (document) {
    for (dom::Element* iframe : IframesOfDocument(document)) count += iframe->X().contentWindow || iframe->X().frameBlankPending;
  }
  return count;
}

Quanta::Object* ChildWindowAt(dom::Document* document, uint32_t index) {
  if (!document) return nullptr;
  uint32_t at = 0;
  for (dom::Element* iframe : IframesOfDocument(document)) {
    if (!iframe->X().contentWindow && !iframe->X().frameBlankPending) continue;
    if (at++ != index) continue;
    EnsureFrameDocument(iframe);
    return iframe->X().contentWindow;
  }
  return nullptr;
}
Quanta::Object* ChildWindowNamed(dom::Document* document, const std::string& name) {
  if (!document) return nullptr;
  // (Only the frames of the document's own tree are named in the window, not those in a shadow tree: the document keeps them as they come and go, and most have none.)
  Quanta::Object* found = nullptr;
  dom::Element* first = nullptr;
  for (dom::Element* iframe : *dom::IframeElementsOf(document)) {
    if (dom::GetAttribute(iframe, "name") != name) continue;
    EnsureFrameDocument(iframe);
    if (!iframe->X().contentWindow) continue;
    // (The first in the order of the tree, as the walk of the tree found it.)
    if (!first || (dom::CompareDocumentPosition(first, iframe) & dom::kPreceding) != 0) {
      first = iframe;
      found = iframe->X().contentWindow;
    }
  }
  return found;
}

}  // namespace solar::html

namespace solar::html {

double ScriptMillis() { return g_scriptMs; }

// For the scripts of the program's: the window's load event waits for a picture of the markup (DelayDocumentLoad says whether it has to; ResumeDocumentLoad ends the wait).
bool DelayDocumentLoad(dom::Document* document) { return document && DelayLoad(document); }
void ResumeDocumentLoad(dom::Document* document) { if (document) ResumeLoad(document); }

}  // namespace solar::html

namespace solar::html {

const bool g_frameDocumentHookSet = [] {
  dom::g_frameDocumentHook = [](dom::Element* iframe) { EnsureFrameDocument(iframe); };
  return true;
}();

void EnsureFrameDocument(dom::Element* iframe) {
  if (!iframe || !iframe->extras || !iframe->extras->frameBlankPending || iframe->extras->contentDocument) return;
  iframe->extras->frameBlankPending = false;
  dom::Document* parent = iframe->nodeDocument;
  if (!parent || !parent->window) return;
  MakeInitialBlank(iframe);
}

bool HasIframes(dom::Document* document) { return document && !IframesOfDocument(document).empty(); }

void RefreshFrameControls(dom::Document* document) {
  if (!document) return;
  for (dom::Element* iframe : IframesOfDocument(document)) {
    dom::Document* inner = iframe->X().contentDocument;
    if (!inner || !inner->context || inner->frameElement != iframe) continue;
    if (inner->realm) RunAs(*inner->realm, [&] { RefreshControls(inner); });
    RefreshFrameControls(inner);
  }
}

dom::Document* DocumentOfMover(dom::Document* top, uint32_t mover) { return mover == 0 ? top : MoverIn(top, mover, 0); }

}  // namespace solar::html
