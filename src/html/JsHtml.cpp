/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <cstdio>
#include <type_traits>
#include <string>

#include "solar/url/Origin.h"
#include "solar/url/Parser.h"
#include "solar/dom/CustomElements.h"
#include "solar/net/UserAgent.h"
#include "solar/web/FetchBindings.h"
#include "solar/web/FetchBindingsInternal.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/web/BuiltinScripts.h"
#include "solar/html/Csp.h"
#include "solar/html/HtmlBindings.h"
#include "solar/dom/MediaHook.h"
#include "solar/dom/Damage.h"
#include "solar/dom/Range.h"
#include "solar/html/Errors.h"
#include "solar/html/Frames.h"
#include "solar/html/Modules.h"
#include <algorithm>
#include <fstream>
#include "solar/html/Parser.h"
#include "solar/html/Serializer.h"
#include "solar/html/Xml.h"
#include "solar/web-api/WebApis.h"
#include "solar/web/Scripts.h"

namespace solar::layout {
void InstallLayoutNatives(Quanta::Context& ctx);
}

namespace solar::html {

namespace qe = Quanta::Embed;

const char* FormScript();  // JsForms.cpp
const char* ReflectScript();  // JsReflect.cpp
using Quanta::Context;
using Quanta::DOMObject;
using Quanta::Heap;
using Quanta::Object;
using Quanta::Value;

namespace {

char g_domParserKey;
char g_xmlSerializerKey;

std::string Lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 0x20);
  }
  return out;
}

bool Missing(Context& ctx, qe::Args args, size_t count, const char* interface, const char* member) {
  if (args.size() >= count) return false;
  qe::ThrowTypeError(ctx, std::string("Failed to execute '") + member + "' on '" + interface + "': " + std::to_string(count) + " argument" + (count == 1 ? "" : "s") +
                              " required, but only " + std::to_string(args.size()) + " present.");
  return true;
}

// A DOMString that treats null as empty ([LegacyNullToEmptyString]).
std::optional<std::string> ReadMarkup(Context& ctx, qe::Args args) {
  if (args.empty()) {
    qe::ThrowTypeError(ctx, "1 argument required, but only 0 present.");
    return std::nullopt;
  }
  if (qe::IsNull(args[0])) return std::string();
  std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return std::nullopt;
  return text;
}

// The element a fragment is parsed for, and the node its result goes into: a shadow root stands for its host, and a
// template for its contents.
dom::Element* FragmentContext(dom::Node* node) {
  if (dom::Element* element = dom::AsElement(node)) return element;
  if (node && node->IsFragment() && static_cast<dom::DocumentFragment*>(node)->isShadowRoot) return static_cast<dom::ShadowRoot*>(node)->host;
  return nullptr;
}

dom::Node* FragmentTarget(dom::Node* node) {
  dom::Element* element = dom::AsElement(node);
  if (element && element->namespaceUri == dom::kHtmlNamespace && element->localName == "template" && element->X().templateContents) return element->X().templateContents;
  return node;
}

bool IsXmlNode(const dom::Node* node) {
  const dom::Document* document = node->IsDocument() ? static_cast<const dom::Document*>(node) : node->nodeDocument;
  return document && !document->isHtml;
}

Value DocumentReferrer(Context& ctx, Value t, qe::Args, Value) {
  dom::Node* node = dom::ThisNode(ctx, t);
  if (!node || !node->IsDocument()) return qe::Undefined();
  return qe::FromWtf8(ctx, static_cast<dom::Document*>(node)->referrer);
}

Value GetInnerHtml(Context& ctx, Value t, qe::Args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  if (IsXmlNode(self)) {
    const std::optional<std::string> markup = SerializeXmlChildren(FragmentTarget(self), true);
    if (!markup) {
      dom::Throw(ctx, {"InvalidStateError", "The element could not be serialized as well-formed XML."});
      return qe::Undefined();
    }
    return qe::FromWtf8(ctx, *markup);
  }
  return qe::FromWtf8(ctx, SerializeChildren(FragmentTarget(self)));
}

// The fragment of `markup` in the context, by the parser of the document's kind: nothing, with a SyntaxError raised,
// if XML is not well-formed.
dom::DocumentFragment* ParseFragmentFor(Context& ctx, dom::Element* context, const std::string& markup, bool unsafe = false) {
  if (context && context->nodeDocument && !context->nodeDocument->isHtml) {
    dom::DocumentFragment* fragment = dom::NewDocumentFragment(ctx, context->nodeDocument);
    const XmlResult result = ParseXmlFragment(ctx, context, markup, fragment);
    if (!result.ok) {
      dom::Throw(ctx, {"SyntaxError", "The markup is not well-formed XML: " + result.error});
      return nullptr;
    }
    return fragment;
  }
  return ParseFragment(ctx, context, markup, ScriptingMode::Inert, nullptr, unsafe);
}

Value SetInnerHtml(Context& ctx, Value t, qe::Args args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  const std::optional<std::string> markup = ReadMarkup(ctx, args);
  if (!markup) return qe::Undefined();
  dom::DocumentFragment* fragment = ParseFragmentFor(ctx, FragmentContext(self), *markup);
  if (!fragment) return qe::Undefined();
  dom::ReplaceAll(FragmentTarget(self), fragment);
  return qe::Undefined();
}

Value SetHtmlUnsafe(Context& ctx, Value t, qe::Args args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  if (Missing(ctx, args, 1, "Element", "setHTMLUnsafe")) return qe::Undefined();
  const std::string markup = qe::IsNull(args[0]) ? std::string() : qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::DocumentFragment* fragment = ParseFragment(ctx, FragmentContext(self), markup, ScriptingMode::Inert, nullptr, true);
  dom::ReplaceAll(FragmentTarget(self), fragment);
  return qe::Undefined();
}

Value GetHtml(Context& ctx, Value t, qe::Args args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  bool serializable = false;
  std::vector<const dom::ShadowRoot*> roots;
  if (!args.empty() && qe::IsObject(args[0])) {
    serializable = qe::Get(ctx, args[0], "serializableShadowRoots").to_boolean();
    if (qe::HasException(ctx)) return qe::Undefined();
    Value list = qe::Get(ctx, args[0], "shadowRoots");
    if (qe::HasException(ctx)) return qe::Undefined();
    if (!qe::IsUndefined(list)) {
      const uint32_t length = qe::ToUint32(ctx, qe::Get(ctx, list, "length"));
      for (uint32_t i = 0; i < length && !qe::HasException(ctx); ++i) {
        dom::Node* node = DOMObject::Cast<dom::Node>(qe::Get(ctx, list, qe::FromWtf8(ctx, std::to_string(i))));
        if (qe::HasException(ctx)) return qe::Undefined();
        const dom::ShadowRoot* root = node && node->IsFragment() && static_cast<dom::DocumentFragment*>(node)->isShadowRoot ? static_cast<dom::ShadowRoot*>(node) : nullptr;
        if (!root) {
          qe::ThrowTypeError(ctx, "Failed to execute 'getHTML': member shadowRoots is not of type ShadowRoot.");
          return qe::Undefined();
        }
        roots.push_back(root);
      }
      if (qe::HasException(ctx)) return qe::Undefined();
    }
  }
  return qe::FromWtf8(ctx, SerializeChildrenWithShadowRoots(FragmentTarget(self), serializable, roots));
}

// Range.createContextualFragment(markup): the markup parsed as it would be in the element the range starts in, with
// its scripts not yet started, so that they run when the fragment is put in a document.
Value CreateContextualFragment(Context& ctx, Value t, qe::Args args, Value) {
  dom::Range* range = Quanta::DOMObject::Cast<dom::Range>(t);
  if (!range) {
    qe::ThrowTypeError(ctx, "Illegal invocation");
    return qe::Undefined();
  }
  if (Missing(ctx, args, 1, "Range", "createContextualFragment")) return qe::Undefined();
  const std::string markup = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::Node* node = range->startNode;
  dom::Element* context = nullptr;
  if (dom::Element* element = dom::AsElement(node)) context = element;
  else if (node && !node->IsDocument() && !node->IsFragment()) context = dom::AsElement(node->parentNode);
  if (!context || (context->IsHtml("html") && context->nodeDocument && context->nodeDocument->isHtml)) {
    dom::Document* owner = node && node->IsDocument() ? static_cast<dom::Document*>(node) : node ? node->nodeDocument : nullptr;
    context = dom::NewElement(ctx, owner, "body", dom::kHtmlNamespace);
  }
  dom::DocumentFragment* fragment = ParseFragment(ctx, context, markup, ScriptingMode::Fragment);
  for (dom::Node* n = fragment->firstChild; n; n = n->NextInTree(fragment)) {
    if (dom::Element* element = dom::AsElement(n); element && element->IsHtml("script") && element->extras) element->extras->scriptStarted = false;
  }
  return qe::FromObject(fragment);
}

Value ParseHtmlUnsafe(Context& ctx, Value, qe::Args args, Value) {
  if (Missing(ctx, args, 1, "Document", "parseHTMLUnsafe")) return qe::Undefined();
  const std::string markup = qe::IsNull(args[0]) ? std::string() : qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::Document* document = dom::NewDocument(ctx, true);
  document->contentType = "text/html";
  ParseDocument(ctx, document, markup, ScriptingMode::Disabled, nullptr, nullptr, true);
  return qe::FromObject(document);
}

Value GetOuterHtml(Context& ctx, Value t, qe::Args, Value) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (!self) return qe::Undefined();
  if (IsXmlNode(self)) {
    const std::optional<std::string> markup = SerializeXml(self, true);
    if (!markup) {
      dom::Throw(ctx, {"InvalidStateError", "The element could not be serialized as well-formed XML."});
      return qe::Undefined();
    }
    return qe::FromWtf8(ctx, *markup);
  }
  return qe::FromWtf8(ctx, SerializeNode(self));
}

Value SetOuterHtml(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (!self) return qe::Undefined();
  const std::optional<std::string> markup = ReadMarkup(ctx, args);
  if (!markup) return qe::Undefined();
  dom::Node* parent = self->parentNode;
  if (!parent) return qe::Undefined();
  if (parent->IsDocument()) {
    dom::Throw(ctx, {"NoModificationAllowedError", "Failed to set the 'outerHTML' property on 'Element': This element's parent is of type '#document', which is not an element node."});
    return qe::Undefined();
  }
  dom::Element* context = dom::AsElement(parent);
  if (!context) {
    // A fragment is no context: the body element stands for it.
    context = dom::NewElement(ctx, self->nodeDocument, "body", dom::kHtmlNamespace);
  }
  dom::DocumentFragment* fragment = ParseFragmentFor(ctx, context, *markup);
  if (!fragment) return qe::Undefined();
  if (auto error = dom::ReplaceChild(parent, fragment, self)) dom::Throw(ctx, *error);
  return qe::Undefined();
}

Value InsertAdjacentHtml(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (!self || Missing(ctx, args, 2, "Element", "insertAdjacentHTML")) return qe::Undefined();
  const std::string position = Lower(qe::ToWtf8(ctx, args[0]));
  const std::string markup = qe::HasException(ctx) ? "" : qe::ToWtf8(ctx, args[1]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::Node* contextNode = nullptr;
  if (position == "beforebegin" || position == "afterend") {
    contextNode = self->parentNode;
    if (!contextNode || contextNode->IsDocument()) {
      dom::Throw(ctx, {"NoModificationAllowedError", "The element has no parent that can be modified."});
      return qe::Undefined();
    }
  } else if (position == "afterbegin" || position == "beforeend") {
    contextNode = self;
  } else {
    dom::Throw(ctx, {"SyntaxError", "The value provided ('" + position + "') is not one of 'beforebegin', 'afterbegin', 'beforeend', or 'afterend'."});
    return qe::Undefined();
  }
  dom::Element* context = dom::AsElement(contextNode);
  if (!context || (context->namespaceUri == dom::kHtmlNamespace && context->localName == "html" && context->nodeDocument && context->nodeDocument->isHtml)) {
    context = dom::NewElement(ctx, self->nodeDocument, "body", dom::kHtmlNamespace);
  }
  dom::DocumentFragment* fragment = ParseFragmentFor(ctx, context, markup);
  if (!fragment) return qe::Undefined();
  std::optional<dom::DomError> error;
  if (position == "beforebegin") error = dom::PreInsert(fragment, self->parentNode, self);
  else if (position == "afterbegin") error = dom::PreInsert(fragment, self, self->firstChild);
  else if (position == "beforeend") error = dom::PreInsert(fragment, self, nullptr);
  else error = dom::PreInsert(fragment, self->parentNode, self->nextSibling);
  if (error) dom::Throw(ctx, *error);
  return qe::Undefined();
}

// ---- DOMParser ----

struct JsDomParser : DOMObject {
  void Visit(Quanta::Visitor&) {}
};

Value ConstructDomParser(Context& ctx, Value, qe::Args, Value newTarget) {
  if (qe::IsUndefined(newTarget)) {
    qe::ThrowTypeError(ctx, "Failed to construct 'DOMParser': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    return qe::Undefined();
  }
  Object* prototype = qe::PrototypeFromNewTarget(ctx, newTarget);
  if (qe::HasException(ctx)) return qe::Undefined();
  JsDomParser* parser = Heap::Allocate<JsDomParser>();
  parser->initialize_prototype(prototype ? prototype : static_cast<Object*>(qe::GetRealmData(ctx, &g_domParserKey)));
  return qe::FromObject(parser);
}

Value ParseFromString(Context& ctx, Value t, qe::Args args, Value) {
  if (!DOMObject::Cast<JsDomParser>(t)) {
    qe::ThrowTypeError(ctx, "Illegal invocation");
    return qe::Undefined();
  }
  if (Missing(ctx, args, 2, "DOMParser", "parseFromString")) return qe::Undefined();
  const std::string markup = qe::ToWtf8(ctx, args[0]);
  const std::string type = qe::HasException(ctx) ? "" : qe::ToWtf8(ctx, args[1]);
  if (qe::HasException(ctx)) return qe::Undefined();
  if (type == "text/html") {
    dom::Document* document = dom::NewDocument(ctx, true);
    document->contentType = "text/html";
    if (dom::Document* current = dom::AssociatedDocument(ctx)) document->url = current->url;
    ParseDocument(ctx, document, markup, ScriptingMode::Disabled, nullptr, nullptr, false);
    return qe::FromObject(document);
  }
  if (type == "text/xml" || type == "application/xml" || type == "application/xhtml+xml" || type == "image/svg+xml") {
    dom::Document* document = dom::NewDocument(ctx, false, true);
    document->contentType = type;
    if (dom::Document* current = dom::AssociatedDocument(ctx)) document->url = current->url;
    const XmlResult result = ParseXmlDocument(ctx, document, markup);
    if (!result.ok) {
      // A document that says what was wrong with the markup, in the element the browsers make for it.
      while (document->firstChild) dom::RemoveUnchecked(document->firstChild);
      dom::Element* error = dom::NewElement(ctx, document, "parsererror", "http://www.mozilla.org/newlayout/xml/parsererror.xml");
      dom::AppendChild(error, dom::NewText(ctx, document, result.error));
      dom::AppendChild(document, error);
    }
    return qe::FromObject(document);
  }
  qe::ThrowTypeError(ctx, "Failed to execute 'parseFromString' on 'DOMParser': The provided value '" + type + "' is not a valid enum value of type SupportedType.");
  return qe::Undefined();
}

// document.forms and the like: the same collection each time, as the standard has it.
template <const char* Which, int Index>
Value GetDocumentCollection(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self) return qe::Undefined();
  if (!self->specialCollections[Index]) {
    Value collection = dom::GetSpecialCollection(ctx, self, Which);
    self->specialCollections[Index] = collection.as_object();
    self->NoteWrite();
  }
  return qe::FromObject(self->specialCollections[Index]);
}

constexpr char kForms[] = "forms";
constexpr char kImages[] = "images";
constexpr char kLinks[] = "links";
constexpr char kAnchors[] = "anchors";
constexpr char kEmbeds[] = "embeds";
constexpr char kScripts[] = "scripts";

// ---- XMLSerializer ----

struct JsXmlSerializer : DOMObject {
  void Visit(Quanta::Visitor&) {}
};

Value ConstructXmlSerializer(Context& ctx, Value, qe::Args, Value newTarget) {
  if (qe::IsUndefined(newTarget)) {
    qe::ThrowTypeError(ctx, "Failed to construct 'XMLSerializer': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    return qe::Undefined();
  }
  Object* prototype = qe::PrototypeFromNewTarget(ctx, newTarget);
  if (qe::HasException(ctx)) return qe::Undefined();
  JsXmlSerializer* serializer = Heap::Allocate<JsXmlSerializer>();
  serializer->initialize_prototype(prototype ? prototype : static_cast<Object*>(qe::GetRealmData(ctx, &g_xmlSerializerKey)));
  return qe::FromObject(serializer);
}

Value SerializeToString(Context& ctx, Value t, qe::Args args, Value) {
  if (!DOMObject::Cast<JsXmlSerializer>(t)) {
    qe::ThrowTypeError(ctx, "Illegal invocation");
    return qe::Undefined();
  }
  if (Missing(ctx, args, 1, "XMLSerializer", "serializeToString")) return qe::Undefined();
  dom::Node* node = DOMObject::Cast<dom::Node>(args[0]);
  if (!node) {
    qe::ThrowTypeError(ctx, "Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'.");
    return qe::Undefined();
  }
  // An HTML document is serialized as the HTML syntax would not do: as XML, with the HTML namespace.
  const std::optional<std::string> markup = SerializeXml(node, false);
  if (!markup) {
    dom::Throw(ctx, {"InvalidStateError", "The node could not be serialized."});
    return qe::Undefined();
  }
  return qe::FromWtf8(ctx, *markup);
}

// ---- What the HTML Standard adds to Document ----

bool IsHtml(const dom::Node* node, std::string_view name) {
  const dom::Element* element = dom::AsElement(node);
  return element && element->namespaceUri == dom::kHtmlNamespace && element->localName == name;
}

dom::Element* HeadOf(dom::Document* document) {
  dom::Element* root = document->DocumentElement();
  if (!root) return nullptr;
  for (dom::Node* child = root->firstChild; child; child = child->nextSibling) {
    if (IsHtml(child, "head")) return static_cast<dom::Element*>(child);
  }
  return nullptr;
}

dom::Element* BodyOf(dom::Document* document) {
  dom::Element* root = document->DocumentElement();
  if (!root || !IsHtml(root, "html")) return nullptr;
  for (dom::Node* child = root->firstChild; child; child = child->nextSibling) {
    if (IsHtml(child, "body") || IsHtml(child, "frameset")) return static_cast<dom::Element*>(child);
  }
  return nullptr;
}

dom::Element* TitleElementOf(dom::Document* document) {
  for (dom::Node* node = document->NextInTree(document); node; node = node->NextInTree(document)) {
    if (IsHtml(node, "title")) return static_cast<dom::Element*>(node);
  }
  return nullptr;
}

Value GetHead(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  return self ? dom::NodeValue(HeadOf(self)) : qe::Undefined();
}

Value GetBody(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  return self ? dom::NodeValue(BodyOf(self)) : qe::Undefined();
}

Value SetBody(Context& ctx, Value t, qe::Args args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self) return qe::Undefined();
  dom::Node* value = args.empty() || qe::IsNull(args[0]) ? nullptr : DOMObject::Cast<dom::Node>(args[0]);
  if (!value || !(IsHtml(value, "body") || IsHtml(value, "frameset"))) {
    dom::Throw(ctx, {"HierarchyRequestError", "The new body must be a body or frameset element."});
    return qe::Undefined();
  }
  dom::Element* current = BodyOf(self);
  if (current == value) return qe::Undefined();
  std::optional<dom::DomError> error;
  if (current) error = dom::ReplaceChild(current->parentNode, value, current);
  else if (!self->DocumentElement()) error = dom::DomError{"HierarchyRequestError", "There is no document element to put the body in."};
  else error = dom::AppendChild(self->DocumentElement(), value);
  if (error) dom::Throw(ctx, *error);
  return qe::Undefined();
}

// Strips and collapses ASCII whitespace, as the title does.
std::string CollapseWhitespace(const std::string& text) {
  std::string out;
  bool pending = false;
  for (char c : text) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') {
      pending = !out.empty();
    } else {
      if (pending) out += ' ';
      pending = false;
      out += c;
    }
  }
  return out;
}

Value GetTitle(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self) return qe::Undefined();
  const dom::Element* title = TitleElementOf(self);
  return qe::FromWtf8(ctx, title ? CollapseWhitespace(title->DescendantText()) : "");
}

Value SetTitle(Context& ctx, Value t, qe::Args args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self || Missing(ctx, args, 1, "Document", "title")) return qe::Undefined();
  const std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  dom::Element* title = TitleElementOf(self);
  if (!title) {
    dom::Element* head = HeadOf(self);
    if (!head || !IsHtml(self->DocumentElement(), "html")) return qe::Undefined();
    title = dom::NewElement(ctx, self, "title", dom::kHtmlNamespace);
    dom::InsertUnchecked(title, head, nullptr);
  }
  dom::SetTextContent(ctx, title, text);
  return qe::Undefined();
}

Value GetReadyState(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  return self ? qe::FromWtf8(ctx, self->readyState) : qe::Undefined();
}

Value GetCurrentScript(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  return self ? dom::NodeValue(self->currentScript) : qe::Undefined();
}

// The window of a document that has one: the global object of this realm.
Value GetDefaultView(Context& ctx, Value t, qe::Args, Value) {
  dom::Document* self = dom::ThisDocument(ctx, t);
  if (!self) return qe::Undefined();
  return self->window && self->globalObject ? qe::FromObject(self->globalObject) : qe::Null();
}

// __solarDocument() and __solarSetWindow(target): what the window's script is made of.
Value GlobalDocument(Context& ctx, Value, qe::Args, Value) { return qe::FromObject(dom::AssociatedDocument(ctx)); }

// __solarSetHelper(name, fn): a function of the window's script that the program calls into, kept by name on the
// realm's holder (windowNamedUpdate, fireEvent, fireFocus, reportError, reportRejection, contentHandler).
Value SetHelper(Context& ctx, Value, qe::Args args, Value) {
  if (Object* holder = dom::RealmHolder(ctx); holder && args.size() >= 2) {
    const std::string name = qe::ToWtf8(ctx, args[0]);
    if (!qe::HasException(ctx)) qe::Set(ctx, qe::FromObject(holder), name, args[1]);
  }
  return qe::Undefined();
}

// __solarFormChanged(element): what a form control shows changed (its value, whether it is checked): the page has to be drawn again.
Value FormChanged(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) {
    if (dom::Element* element = dom::ThisElement(ctx, args[0]); element && element->nodeDocument) {
      element->nodeDocument->NoteWrite();
      dom::MarkControlDirty(element);
      dom::NoteDamage(element, dom::kDamageAttributes);  // (:valid, :invalid and :in-range depend on what the control holds)
      dom::NoteTreeChange();
    }
  }
  return qe::Undefined();
}

// __solarNavigate(url, replace) and __solarSubmitPost(url, body, type): the window goes to another document.
Value NavigateTo(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (document && !args.empty()) RequestNavigation(document, qe::ToWtf8(ctx, args[0]), args.size() > 1 && qe::ToBoolean(args[1]));
  return qe::Undefined();
}
Value Reload(Context& ctx, Value, qe::Args, Value) {
  if (dom::Document* document = dom::AssociatedDocument(ctx)) RequestReload(document);
  return qe::Undefined();
}
Value SubmitPost(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (document && args.size() >= 3) {
    // (A Blob is a body of bytes: a multipart one with files in it.)
    const web::JsBlob* blob = Quanta::DOMObject::Cast<web::JsBlob>(args[1]);
    RequestNavigation(document, qe::ToWtf8(ctx, args[0]), false, "POST", blob ? std::string(blob->Bytes()) : qe::ToWtf8(ctx, args[1]), qe::ToWtf8(ctx, args[2]));
  }
  return qe::Undefined();
}

// __solarHistoryChanged(what, delta, url, state bytes): see FrameEnvironment::HistoryChanged.
Value HistoryChanged(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (!document || args.size() < 3) return qe::Undefined();
  std::string state;
  if (args.size() > 3) {
    if (const auto bytes = qe::BytesOf(args[3])) state.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
  }
  NoteHistoryChanged(document, static_cast<int>(qe::ToNumber(ctx, args[0])), static_cast<int>(qe::ToNumber(ctx, args[1])), qe::ToWtf8(ctx, args[2]), state);
  return qe::Undefined();
}

// __solarStateBytes(value): the value serialized for storage (https://html.spec.whatwg.org/multipage/structured-data.html#structuredserializeforstorage); a DataCloneError where it cannot be.
Value StateBytes(Context& ctx, Value, qe::Args args, Value) {
  qe::SerializeOptions options;
  options.for_storage = true;
  qe::SerializedData data;
  if (!qe::Serialize(ctx, args.empty() ? qe::Undefined() : args[0], options, data)) return qe::Undefined();
  return qe::NewUint8Array(ctx, std::span<const uint8_t>(data.bytes.data(), data.bytes.size()));
}

// __solarStateValue(bytes): the value those bytes are of; null where they are none.
Value StateValue(Context& ctx, Value, qe::Args args, Value) {
  const auto bytes = args.empty() ? std::nullopt : qe::BytesOf(args[0]);
  if (!bytes || bytes->empty()) return qe::Null();
  qe::SerializedData data;
  data.for_storage = true;
  data.bytes.assign(bytes->begin(), bytes->end());
  const Value value = qe::Deserialize(ctx, data);
  if (qe::HasException(ctx)) {
    ctx.clear_exception();
    return qe::Null();
  }
  return value;
}

// __solarLoadedState(): the bytes of the state of the entry this document was loaded for, if it has one.
Value LoadedState(Context& ctx, Value, qe::Args, Value) {
  const std::string state = LoadedHistoryState(dom::AssociatedDocument(ctx));
  if (state.empty()) return qe::Undefined();
  return qe::NewUint8Array(ctx, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(state.data()), state.size()));
}

// __solarSetDocumentUrl(url): where a fragment navigation moves the page's address.
Value SetDocumentUrl(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  if (document && !args.empty()) {
    document->url = qe::ToWtf8(ctx, args[0]);
    document->NoteWrite();
  }
  return qe::Undefined();
}

Value SetWindowTarget(Context& ctx, Value, qe::Args args, Value) {
  dom::Document* document = dom::AssociatedDocument(ctx);
  web::JsEventTarget* target = args.empty() ? nullptr : DOMObject::Cast<web::JsEventTarget>(args[0]);
  if (document && target) {
    document->window = target;
    document->NoteWrite();
    web::SetWindowEventTarget(ctx, target);
  }
  return qe::Undefined();
}

template <typename Host>
void Install(Host& host) {
  Context& ctx = host.GetContext();
  Object* element = dom::InterfacePrototype(ctx, dom::Interface::Element);
  qe::DefineAccessor(element, "innerHTML", GetInnerHtml, dom::Reactions<SetInnerHtml>);
  qe::DefineAccessor(element, "outerHTML", GetOuterHtml, dom::Reactions<SetOuterHtml>);
  qe::DefineMethod(element, "insertAdjacentHTML", dom::Reactions<InsertAdjacentHtml>, 2);
  qe::DefineMethod(element, "setHTMLUnsafe", dom::Reactions<SetHtmlUnsafe>, 1);
  qe::DefineMethod(element, "getHTML", GetHtml, 0);
  Object* shadowRoot = dom::InterfacePrototype(ctx, dom::Interface::ShadowRoot);
  qe::DefineAccessor(shadowRoot, "innerHTML", GetInnerHtml, dom::Reactions<SetInnerHtml>);
  qe::DefineMethod(shadowRoot, "setHTMLUnsafe", dom::Reactions<SetHtmlUnsafe>, 1);
  qe::DefineMethod(shadowRoot, "getHTML", GetHtml, 0);

  DefineHtmlElementInterfaces(ctx);
  DefineFrameNatives(ctx);
  DefineFocusMembers(ctx);
  DefineErrorNatives(ctx);
  DefineDocumentWriting(ctx);
  InstallFrameHooks();
  Object* document = dom::InterfacePrototype(ctx, dom::Interface::Document);
  qe::DefineAccessor(document, "head", GetHead, nullptr);
  qe::DefineAccessor(document, "body", GetBody, SetBody);
  qe::DefineAccessor(document, "title", GetTitle, SetTitle);
  qe::DefineAccessor(document, "readyState", GetReadyState, nullptr);
  qe::DefineAccessor(document, "forms", GetDocumentCollection<kForms, 0>, nullptr);
  qe::DefineAccessor(document, "images", GetDocumentCollection<kImages, 1>, nullptr);
  qe::DefineAccessor(document, "links", GetDocumentCollection<kLinks, 2>, nullptr);
  qe::DefineAccessor(document, "anchors", GetDocumentCollection<kAnchors, 3>, nullptr);
  qe::DefineAccessor(document, "embeds", GetDocumentCollection<kEmbeds, 4>, nullptr);
  qe::DefineAccessor(document, "plugins", GetDocumentCollection<kEmbeds, 4>, nullptr);
  qe::DefineAccessor(document, "scripts", GetDocumentCollection<kScripts, 5>, nullptr);
  qe::DefineAccessor(document, "currentScript", GetCurrentScript, nullptr);
  qe::DefineAccessor(document, "defaultView", GetDefaultView, nullptr);
  qe::DefineGlobalFunction(ctx, "__solarDocument", GlobalDocument, 0);
  qe::DefineGlobalFunction(ctx, "__solarSetWindow", SetWindowTarget, 1);
  qe::DefineGlobalFunction(ctx, "__solarDelayLoad", [](Context& c, Value, qe::Args, Value) { return qe::FromBool(DelayDocumentLoad(dom::AssociatedDocument(c))); }, 0);
  qe::DefineGlobalFunction(ctx, "__solarResumeLoad", [](Context& c, Value, qe::Args, Value) { ResumeDocumentLoad(dom::AssociatedDocument(c)); return qe::Undefined(); }, 0);
  qe::DefineGlobalFunction(ctx, "__solarSetDocumentUrl", SetDocumentUrl, 1);
  qe::DefineGlobalFunction(ctx, "__solarCreatorOrigin", [](Context& c, Value, qe::Args, Value) {
    const dom::Document* own = dom::AssociatedDocument(c);
    const std::optional<url::Url> address = own ? url::Parse(CreatorUrl(own)) : std::nullopt;
    return qe::FromWtf8(c, address ? url::SerializeOrigin(*address) : std::string("null"));
  }, 0);
  qe::DefineGlobalFunction(ctx, "__solarHistoryChanged", HistoryChanged, 4);
  qe::DefineGlobalFunction(ctx, "__solarStateBytes", StateBytes, 1);
  qe::DefineGlobalFunction(ctx, "__solarStateValue", StateValue, 1);
  qe::DefineGlobalFunction(ctx, "__solarLoadedState", LoadedState, 0);
  qe::DefineGlobalFunction(ctx, "__solarSetHelper", SetHelper, 2);
  qe::DefineGlobalFunction(ctx, "__solarFormChanged", FormChanged, 1);
  qe::DefineGlobalFunction(ctx, "__solarNavigate", NavigateTo, 2);
  qe::DefineGlobalFunction(ctx, "__solarNavigationPolicy", [](Context& c, Value, qe::Args args, Value) { SetNextNavigationPolicy(args.empty() ? std::string() : qe::ToWtf8(c, args[0])); return qe::Undefined(); }, 1);
  qe::DefineGlobalFunction(ctx, "__solarReload", Reload, 0);
  qe::DefineGlobalFunction(ctx, "__solarSubmitPost", SubmitPost, 3);

  qe::DefineStaticMethod(qe::Get(ctx, qe::FromObject(dom::InterfacePrototype(ctx, dom::Interface::Document)), "constructor").as_object(), "parseHTMLUnsafe", ParseHtmlUnsafe, 1);
  Value rangePrototype = qe::Get(ctx, qe::Get(ctx, qe::FromObject(ctx.get_global_object()), "Range"), "prototype");
  if (qe::IsObject(rangePrototype)) qe::DefineMethod(rangePrototype.as_object(), "createContextualFragment", dom::Reactions<CreateContextualFragment>, 1);

  qe::ClassRef serializer = qe::DefineClass(ctx, "XMLSerializer", ConstructXmlSerializer, 0);
  qe::SetRealmData(ctx, &g_xmlSerializerKey, serializer.prototype);
  qe::DefineMethod(serializer.prototype, "serializeToString", SerializeToString, 1);
  qe::DefineGlobal(ctx, "XMLSerializer", serializer.constructor);

  qe::ClassRef parser = qe::DefineClass(ctx, "DOMParser", ConstructDomParser, 0);
  qe::SetRealmData(ctx, &g_domParserKey, parser.prototype);
  qe::DefineMethod(parser.prototype, "parseFromString", ParseFromString, 2);
  qe::DefineGlobal(ctx, "DOMParser", parser.constructor);
}

}  // namespace

namespace {

// A page's global object, in script: window and its other names for itself, the document, and the
// EventTarget methods the window has (an event on the document goes on to it).
// What pages take for granted of a browser, and a page that is not shown to anyone has little to say of: the history, storage (kept for the page only), cookies,
// the visibility of the document, random values and idle callbacks.
const char* const kPlatformScript = R"JS(
(function () {
  // (The URL made here: a page may put its own in the place of the global -- soundcloud's iframes do, with one that throws 'Invalid URL' for the address of the document -- and what this script reads with it is not for the page to change.)
  const URL = globalThis.URL;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const moveUrl = globalThis.__solarMoveUrl;
  delete globalThis.__solarMoveUrl;
  // The program is told of every move (the window's address and its back and forward are the browser's).
  const tellMove = globalThis.__solarHistoryChanged;
  delete globalThis.__solarHistoryChanged;
  const note = (what, delta, url, bytes) => { if (typeof tellMove === "function") tellMove(what, delta, url, bytes); };
  // A state is kept as a copy of what was given (and the program keeps it with the window's entry, for a document that is loaded for the entry again).
  const toBytes = globalThis.__solarStateBytes, fromBytes = globalThis.__solarStateValue, loadedState = globalThis.__solarLoadedState;
  delete globalThis.__solarStateBytes;
  delete globalThis.__solarStateValue;
  delete globalThis.__solarLoadedState;
  const stored = (state) => {
    const bytes = toBytes(state === undefined ? null : state);
    return { bytes, state: fromBytes(bytes) };
  };

  // ---- History ----
  class History {
    constructor(access) { access.history = this; }
  }
  const entries = [{ state: null, url: document.URL }];
  {
    const bytes = typeof loadedState === "function" ? loadedState() : undefined;
    if (bytes) { entries[0].state = fromBytes(bytes); entries[0].bytes = bytes; }
  }
  let index = 0;
  let scrollRestoration = "auto";
  // The address a state is given, as the History API reads it: against the API base URL (an about:blank document has its creator's, which document.baseURI says, and not its own),
  // and only where the document could have it: one of the origin it has (an about:blank or srcdoc document has its creator's, unless a sandbox leaves it none), and an address
  // that does not parse is a SecurityError, not a TypeError. (youtube makes a hidden about:blank iframe of its own origin and calls replaceState(null, "", "/") in it.)
  const urlFor = (url) => {
    const securityError = (what) => new DOMException(what, "SecurityError");
    const inheritsOrigin = document.URL === "about:blank" || document.URL === "about:srcdoc";
    let target;
    try { target = new URL(url === undefined || url === null ? document.URL : String(url), inheritsOrigin ? document.baseURI : document.URL); }
    catch (e) { throw securityError("A history state object with URL '" + String(url) + "' cannot be created in a document with origin '" + (inheritsOrigin ? "null" : new URL(document.URL).origin) + "'."); }
    let hereOrigin, hereProtocol;
    if (inheritsOrigin) {
      const frame = window.frameElement;
      const sandboxed = !!(frame && frame.hasAttribute("sandbox") && !String(frame.getAttribute("sandbox")).split(/\s+/).includes("allow-same-origin"));
      const creator = new URL(document.baseURI);
      hereOrigin = sandboxed ? "null" : creator.origin;
      hereProtocol = creator.protocol;
    } else {
      const here = new URL(document.URL);
      hereOrigin = here.origin;
      hereProtocol = here.protocol;
    }
    if (target.origin !== hereOrigin && !(hereProtocol === "file:" && target.protocol === "file:")) throw securityError("A history state object with URL '" + target.href + "' cannot be created in a document with origin '" + hereOrigin + "'.");
    return target.href;
  };
  // Where the page is scrolled to is kept with the entry that is left, to be put back on the way back to it.
  const keepPlace = () => { entries[index].place = [globalThis.scrollX, globalThis.scrollY]; };
  const withoutHash = (url) => { const at = url.indexOf("#"); return at < 0 ? url : url.slice(0, at); };
  // The element a fragment names is scrolled to (https://html.spec.whatwg.org/multipage/browsing-the-web.html#scroll-to-the-fragment-identifier).
  const scrollToFragment = (url) => {
    const at = url.indexOf("#");
    if (at < 0) return false;
    const raw = url.slice(at + 1);
    let decoded = raw;
    try { decoded = decodeURIComponent(raw); } catch (e) {}
    const named = (name) => (name ? document.getElementById(name) || document.querySelector("a[name=" + JSON.stringify(name) + "]") : null);
    const element = named(raw) || named(decoded);
    if (element) { element.scrollIntoView(); return true; }
    if (raw === "" || decoded.toLowerCase() === "top") { globalThis.scrollTo(globalThis.scrollX, 0); return true; }
    return false;
  };
  // A navigation that only changes the fragment: an entry of this document, and no load.
  const fragmentNavigate = (href, replace) => {
    const from = document.URL;
    // (The Navigation API is told of what is about to happen; it may refuse it, and what it gives back runs when it has happened.)
    const told = hooks && href !== from ? hooks(replace ? "replace" : "push", href, null, true) : null;
    if (told === false) return;
    keepPlace();
    if (replace || href === from) entries[index] = { state: null, url: href };
    else { entries.length = index + 1; entries.push({ state: null, url: href }); index = entries.length - 1; }
    moveUrl(href);
    note(replace || href === from ? 1 : 0, 0, href);
    scrollToFragment(href);
    if (told) told();
    window.dispatchEvent(new PopStateEvent("popstate", { state: null }));
    if (href !== from) setTimeout(() => window.dispatchEvent(new HashChangeEvent("hashchange", { oldURL: from, newURL: href })), 0);
  };
  if (typeof globalThis.__solarRegisterFragment === "function") globalThis.__solarRegisterFragment(fragmentNavigate);
  delete globalThis.__solarRegisterFragment;
  // A page that is come to with a fragment is scrolled to it once it has loaded, unless it has been scrolled meanwhile.
  if (document.URL.includes("#")) addEventListener("load", () => { if (globalThis.scrollY === 0) scrollToFragment(document.URL); }, { once: true });
  const history = Object.create(History.prototype);
  let hooks = null;
  const commit = (replace, href, kept) => {
    if (replace) entries[index] = { ...kept, url: href, key: entries[index].key };
    else { keepPlace(); entries.length = index + 1; entries.push({ ...kept, url: href }); index = entries.length - 1; }
    moveUrl(href);
    note(replace ? 1 : 0, 0, href, kept.bytes);
  };
  const changeState = (replace, state, url) => {
    const kept = stored(state), href = url === undefined || url === null ? entries[index].url : urlFor(url);
    const told = hooks ? hooks(replace ? "replace" : "push", href, kept.state, false) : null;
    if (told === false) return;
    commit(replace, href, kept);
    if (told) told();
  };
  Object.defineProperty(globalThis, "__solarHistory", { value: { entries, index: () => index, urlFor, fragmentNavigate, commit: (replace, href) => commit(replace, href, { state: null }), watch: (watcher) => { hooks = watcher; } }, configurable: true, enumerable: false });
  Object.defineProperties(History.prototype, {
    length: { get() { return entries.length; }, enumerable: true, configurable: true },
    state: { get() { return entries[index].state; }, enumerable: true, configurable: true },
    scrollRestoration: { get() { return scrollRestoration; }, set(value) { if (value === "auto" || value === "manual") scrollRestoration = value; }, enumerable: true, configurable: true },
    pushState: { value(state, title, url) { changeState(false, state, url); }, writable: true, enumerable: true, configurable: true },
    replaceState: { value(state, title, url) { changeState(true, state, url); }, writable: true, enumerable: true, configurable: true },
    go: { value(delta = 0) {
      const by = Math.trunc(Number(delta) || 0), next = index + by;
      if (by === 0) return;
      // (Beyond what this document made is the window's to go to.)
      if (next < 0 || next >= entries.length) { note(3, by, document.URL); return; }
      keepPlace();
      const from = entries[index].url;
      index = next;
      const entry = entries[index];
      note(2, by, entry.url, entry.bytes);
      setTimeout(() => {
        const told = hooks ? hooks("traverse", entry.url, entry.state, from !== entry.url && withoutHash(from) === withoutHash(entry.url), next) : null;
        moveUrl(entry.url);
        if (told) setTimeout(told, 0);
        window.dispatchEvent(new PopStateEvent("popstate", { state: entry.state }));
        if (scrollRestoration === "auto" && entry.place) globalThis.scrollTo(entry.place[0], entry.place[1]);
        if (from !== entry.url && withoutHash(from) === withoutHash(entry.url)) window.dispatchEvent(new HashChangeEvent("hashchange", { oldURL: from, newURL: entry.url }));
      }, 0);
    }, writable: true, enumerable: true, configurable: true },
    back: { value() { this.go(-1); }, writable: true, enumerable: true, configurable: true },
    forward: { value() { this.go(1); }, writable: true, enumerable: true, configurable: true },
  });
  // What the window's back and forward keys ask first: whether this page has an entry that way (then it moves there, and nothing else does).
  Object.defineProperty(globalThis, "__solarHistoryStep", { value: (delta) => { const next = index + delta; if (next < 0 || next >= entries.length) return false; history.go(delta); return true; }, writable: true, enumerable: false, configurable: true });
  define(globalThis, "History", History);
  Object.defineProperty(globalThis, "history", { value: history, writable: true, enumerable: true, configurable: true });
  if (typeof PopStateEvent === "undefined") {
    class PopStateEvent extends Event { constructor(type, init = {}) { super(type, init); this.state = init.state === undefined ? null : init.state; } }
    define(globalThis, "PopStateEvent", PopStateEvent);
  }

  // ---- Storage ----
  class Storage {
    constructor() { throw new TypeError("Illegal constructor"); }
  }
  const makeStorage = () => {
    const data = new Map();
    const target = Object.create(Storage.prototype);
    const api = {
      getItem: (key) => (data.has(String(key)) ? data.get(String(key)) : null),
      setItem: (key, value) => { data.set(String(key), String(value)); },
      removeItem: (key) => { data.delete(String(key)); },
      clear: () => { data.clear(); },
      key: (i) => { const keys = [...data.keys()]; return i >= 0 && i < keys.length ? keys[i] : null; },
    };
    return new Proxy(target, {
      get(object, key, receiver) {
        if (key === "length") return data.size;
        if (typeof key === "string" && key in api) return api[key];
        if (typeof key === "string" && data.has(key)) return data.get(key);
        return Reflect.get(object, key, receiver);
      },
      set(object, key, value) { if (typeof key === "string") data.set(key, String(value)); return true; },
      deleteProperty(object, key) { if (typeof key === "string") data.delete(key); return true; },
      has(object, key) { return (typeof key === "string" && (data.has(key) || key in api || key === "length")) || key in object; },
      ownKeys() { return [...data.keys()]; },
      getOwnPropertyDescriptor(object, key) { return typeof key === "string" && data.has(key) ? { value: data.get(key), writable: true, enumerable: true, configurable: true } : undefined; },
    });
  };
  for (const name of ["getItem", "setItem", "removeItem", "clear", "key"]) define(Storage.prototype, name, function () { throw new TypeError("Illegal invocation"); });
  define(globalThis, "Storage", Storage);
  Object.defineProperty(globalThis, "localStorage", { value: makeStorage(), writable: true, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "sessionStorage", { value: makeStorage(), writable: true, enumerable: true, configurable: true });

  // ---- Document state ----
  const cookies = new Map();
  const documentProto = Document.prototype;
  const accessors = {
    visibilityState: { get() { return "visible"; } },
    hidden: { get() { return false; } },
    webkitHidden: { get() { return false; } },
    webkitVisibilityState: { get() { return "visible"; } },
    fullscreenEnabled: { get() { return false; } },
    fullscreenElement: { get() { return null; } },
    pictureInPictureEnabled: { get() { return false; } },
    cookie: {
      get() { return [...cookies].map(([k, v]) => (v === "" ? k : k + "=" + v)).join("; "); },
      set(text) {
        const parts = String(text).split(";");
        const first = parts[0];
        const at = first.indexOf("=");
        const name = (at < 0 ? "" : first.slice(0, at)).trim(), value = (at < 0 ? first : first.slice(at + 1)).trim();
        const attributes = parts.slice(1).map((p) => p.trim().toLowerCase());
        const expired = attributes.some((a) => a.startsWith("max-age=") && Number(a.slice(8)) <= 0) || attributes.some((a) => a.startsWith("expires=") && Date.parse(a.slice(8)) < Date.now());
        if (expired) cookies.delete(name); else cookies.set(name, value);
      },
    },
  };
  for (const [name, accessor] of Object.entries(accessors)) {
    if (!Object.getOwnPropertyDescriptor(documentProto, name)) Object.defineProperty(documentProto, name, { ...accessor, enumerable: true, configurable: true });
  }
  if (!documentProto.execCommand) define(documentProto, "execCommand", function execCommand() { return false; });
  if (!documentProto.queryCommandSupported) define(documentProto, "queryCommandSupported", function queryCommandSupported() { return false; });

  // ---- Random values, idle callbacks, beacons ----
  if (typeof crypto === "undefined") {
    const fill = (array) => {
      if (!ArrayBuffer.isView(array) || array instanceof Float32Array || array instanceof Float64Array) throw new TypeError("The data argument must be an integer-type TypedArray.");
      if (array.byteLength > 65536) throw new DOMException("The ArrayBufferView's byte length (" + array.byteLength + ") exceeds the number of bytes of entropy available via this API (65536).", "QuotaExceededError");
      const bytes = new Uint8Array(array.buffer, array.byteOffset, array.byteLength);
      for (let i = 0; i < bytes.length; i++) bytes[i] = Math.floor(Math.random() * 256);
      return array;
    };
    class Crypto {
      getRandomValues(array) { return fill(array); }
      randomUUID() {
        const b = new Uint8Array(16);
        fill(b);
        b[6] = (b[6] & 0x0f) | 0x40;
        b[8] = (b[8] & 0x3f) | 0x80;
        const hex = [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
        return hex.slice(0, 8) + "-" + hex.slice(8, 12) + "-" + hex.slice(12, 16) + "-" + hex.slice(16, 20) + "-" + hex.slice(20);
      }
      get subtle() { return undefined; }
    }
    define(globalThis, "Crypto", Crypto);
    Object.defineProperty(globalThis, "crypto", { value: new Crypto(), writable: true, enumerable: true, configurable: true });
  }
  if (typeof requestIdleCallback === "undefined") {
    const made = new WeakMap();
    class IdleDeadline {
      constructor() { throw new TypeError("Illegal constructor"); }
      get didTimeout() { return made.get(this).timedOut; }
      timeRemaining() { return Math.max(0, 50 - (Date.now() - made.get(this).start)); }
    }
    Object.defineProperty(IdleDeadline.prototype, Symbol.toStringTag, { value: "IdleDeadline", configurable: true });
    define(globalThis, "IdleDeadline", IdleDeadline);
    define(globalThis, "requestIdleCallback", function requestIdleCallback(callback, options) {
      const asked = Date.now();
      return setTimeout(() => {
        const deadline = Object.create(IdleDeadline.prototype);
        const timeout = options && options.timeout;
        made.set(deadline, { start: Date.now(), timedOut: timeout > 0 && Date.now() - asked >= timeout });
        callback(deadline);
      }, 1);
    });
    define(globalThis, "cancelIdleCallback", function cancelIdleCallback(handle) { clearTimeout(handle); });
  }
  if (typeof navigator !== "undefined") {
    if (!("connection" in navigator)) Object.defineProperty(navigator, "connection", { value: Object.assign(new EventTarget(), { effectiveType: "4g", downlink: 10, rtt: 50, saveData: false }), configurable: true, enumerable: true });
    if (!("deviceMemory" in navigator)) Object.defineProperty(navigator, "deviceMemory", { value: 8, configurable: true, enumerable: true });
    if (!("mediaDevices" in navigator)) Object.defineProperty(navigator, "mediaDevices", { value: Object.assign(new EventTarget(), { enumerateDevices: () => Promise.resolve([]), getUserMedia: () => Promise.reject(new DOMException("Requested device not found", "NotFoundError")), getSupportedConstraints: () => ({}) }), configurable: true, enumerable: true });
  }
  if (!("visualViewport" in globalThis)) Object.defineProperty(globalThis, "visualViewport", { get() { return Object.assign(new EventTarget(), { width: innerWidth, height: innerHeight, scale: 1, offsetLeft: 0, offsetTop: 0, pageLeft: scrollX, pageTop: scrollY }); }, configurable: true, enumerable: true });
})();
)JS";

const char* const kWindowScript = R"JS(
(function () {
  const ownTimeout = globalThis.setTimeout;  // (a page wraps it to see who sets timers: the program's own frames are not for it)
  let ownFrame;  // (requestAnimationFrame as it is made here, whatever a page puts in its place)
  // (The URL made here: a page may put its own in the place of the global -- soundcloud's iframes do, with one that throws 'Invalid URL' for the address of the document -- and what this script reads with it is not for the page to change.)
  const URL = globalThis.URL;
  const target = new EventTarget();
  __solarSetWindow(target);
  const getDocument = __solarDocument;
  const setDocumentUrl = __solarSetDocumentUrl;
  const creatorOrigin = __solarCreatorOrigin;
  delete globalThis.__solarCreatorOrigin;
  const navigateTo = __solarNavigate;
  const reloadNow = __solarReload;
  delete globalThis.__solarReload;
  Object.defineProperty(globalThis, "__solarMoveUrl", { value: setDocumentUrl, configurable: true });
  // (The history script, which keeps the entries, gives back what a navigation to a fragment does.)
  let fragmentNavigate = (href) => setDocumentUrl(href);
  Object.defineProperty(globalThis, "__solarRegisterFragment", { value: (navigate) => { fragmentNavigate = navigate; }, configurable: true });
  const setHelper = __solarSetHelper;
  const parentWindow = __solarParent;
  const frameElement = __solarFrameElement;
  const childCount = __solarChildCount;
  const childWindow = __solarChildWindow;
  const markTrusted = globalThis.__solarMarkTrusted;  // (an event the program makes is the browser's own: isTrusted)
  const trusted = (event) => { if (markTrusted) markTrusted(event); return event; };
  setHelper("fireEvent", (target, type) => target.dispatchEvent(trusted(new Event(type))));
  // The events of a page's own life, for the program (Frames.cpp).
  setHelper("firePage", (type) => (type === "DOMContentLoaded" ? document.dispatchEvent(trusted(new Event(type, { bubbles: true }))) : globalThis.dispatchEvent(trusted(new Event(type)))));
  // The error event of the window for an exception nothing caught, and the rejection events for a promise. An error
  // in a handler of the error event is not reported again, as that would never end.
  let reporting = false;
  setHelper("reportError",
    (error, message, filename, lineno, colno) => {
      if (reporting) return false;
      reporting = true;
      try {
        const event = new ErrorEvent("error", { message, filename, lineno, colno, error, cancelable: true });
        target.dispatchEvent(trusted(event));
        return event.defaultPrevented;
      } finally {
        reporting = false;
      }
    });
  setHelper("reportRejection",
    (promise, reason, handled) => {
      const event = new PromiseRejectionEvent(handled ? "rejectionhandled" : "unhandledrejection", { promise, reason, cancelable: !handled });
      target.dispatchEvent(trusted(event));
      return event.defaultPrevented;
    });
  setHelper("fireFocus", (target, type, related, bubbles) => target.dispatchEvent(trusted(new FocusEvent(type, { bubbles, composed: true, relatedTarget: related, view: globalThis }))));
  // The constructors of elements that HTML names as functions: new Image(width, height), new Audio(src), new Option(text, value, defaultSelected, selected).
  const defineGlobal = (name, value) => Object.defineProperty(globalThis, name, { value, writable: true, enumerable: false, configurable: true });
  const Image = function Image(width, height) {
    const element = getDocument().createElement("img");
    if (width !== undefined) element.setAttribute("width", String(width));
    if (height !== undefined) element.setAttribute("height", String(height));
    return element;
  };
  Image.prototype = globalThis.HTMLImageElement.prototype;
  defineGlobal("Image", Image);
  // The documents of HTML are HTMLDocuments (the one of new Document(), of XML, is a Document).
  {
    const HTMLDocument = ({ HTMLDocument: class { constructor() { throw new TypeError("Illegal constructor"); } } }).HTMLDocument;
    Object.setPrototypeOf(HTMLDocument, Document);
    Object.setPrototypeOf(HTMLDocument.prototype, Document.prototype);
    Object.defineProperty(HTMLDocument.prototype, Symbol.toStringTag, { value: "HTMLDocument", configurable: true });
    defineGlobal("HTMLDocument", HTMLDocument);
    const make = (doc) => { if (doc && doc.contentType === "text/html" && Object.getPrototypeOf(doc) === Document.prototype) Object.setPrototypeOf(doc, HTMLDocument.prototype); return doc; };
    make(getDocument());
    const wrap = (proto, name) => {
      const original = proto && proto[name];
      if (typeof original !== "function") return;
      Object.defineProperty(proto, name, { value: { [name](...args) { return make(original.apply(this, args)); } }[name], writable: true, configurable: true, enumerable: true });
    };
    wrap(globalThis.DOMImplementation && DOMImplementation.prototype, "createHTMLDocument");
    wrap(globalThis.DOMParser && DOMParser.prototype, "parseFromString");
  }
  const Audio = function Audio(src) {
    const element = getDocument().createElement("audio");
    element.setAttribute("preload", "auto");
    if (src !== undefined) element.setAttribute("src", String(src));
    return element;
  };
  Audio.prototype = globalThis.HTMLAudioElement.prototype;
  defineGlobal("Audio", Audio);
  const Option = function Option(text, value, defaultSelected, selected) {
    const element = getDocument().createElement("option");
    if (text !== undefined) element.appendChild(getDocument().createTextNode(String(text)));
    if (value !== undefined) element.setAttribute("value", String(value));
    if (defaultSelected) element.setAttribute("selected", "");
    if (selected !== undefined) element.selected = !!selected;
    return element;
  };
  Option.prototype = globalThis.HTMLOptionElement.prototype;
  defineGlobal("Option", Option);
  // btoa and atob (https://infra.spec.whatwg.org/#forgiving-base64): a string of bytes and its base64.
  const base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  defineGlobal("btoa", function btoa(data) {
    if (arguments.length === 0) throw new TypeError("btoa requires 1 argument");
    const input = String(data);
    let out = "";
    for (let i = 0; i < input.length; i += 3) {
      const a = input.charCodeAt(i), b = input.charCodeAt(i + 1), c = input.charCodeAt(i + 2);
      if (a > 255 || b > 255 || c > 255) throw new DOMException("The string to be encoded contains characters outside of the Latin1 range.", "InvalidCharacterError");
      const n = (a << 16) | ((b || 0) << 8) | (c || 0);
      out += base64[(n >> 18) & 63] + base64[(n >> 12) & 63] + (i + 1 < input.length ? base64[(n >> 6) & 63] : "=") + (i + 2 < input.length ? base64[n & 63] : "=");
    }
    return out;
  });
  defineGlobal("atob", function atob(data) {
    if (arguments.length === 0) throw new TypeError("atob requires 1 argument");
    let input = String(data).replace(/[\t\n\f\r ]/g, "");
    if (input.length % 4 === 0) input = input.replace(/==?$/, "");
    if (input.length % 4 === 1 || /[^A-Za-z0-9+/]/.test(input)) throw new DOMException("The string to be decoded is not correctly encoded.", "InvalidCharacterError");
    let out = "", bits = 0, value = 0;
    for (const ch of input) {
      value = (value << 6) | base64.indexOf(ch);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out += String.fromCharCode((value >> bits) & 255);
      }
    }
    return out;
  });
  // window.focus() and blur(): the window has the focus already, and has no other window to give it to.
  for (const name of ["focus", "blur"]) Object.defineProperty(globalThis, name, { value: function () {}, writable: true, enumerable: true, configurable: true });
  for (const name of ["__solarParent", "__solarFrameElement", "__solarChildCount", "__solarChildWindow"]) delete globalThis[name];
  delete globalThis.__solarSetWindow;
  delete globalThis.__solarDocument;
  delete globalThis.__solarSetDocumentUrl;
  delete globalThis.__solarNavigate;
  // window.location: the address of the document, as the parts of a URL. Going to another document is asked of the program.
  const url = () => new URL(getDocument().URL);
  // (What the getters read: the parts of the document's address, parsed again only when it has changed. Nothing is given a copy to change.)
  let seenAddress = null, seenParts = null;
  const parts = () => {
    const address = getDocument().URL;
    if (address !== seenAddress) {
      const u = new URL(address);
      seenParts = { href: u.href, origin: u.origin, protocol: u.protocol, host: u.host, hostname: u.hostname, port: u.port, pathname: u.pathname, search: u.search, hash: u.hash };
      seenAddress = address;
    }
    return seenParts;
  };
  const fragmentOnly = (next, replace) => {
    const current = url();
    let target;
    try { target = new URL(next, current); } catch (e) { throw new DOMException("Failed to parse the URL '" + next + "'", "SyntaxError"); }
    const withoutHash = (u) => { const copy = new URL(u.href); copy.hash = ""; return copy.href; };
    if (withoutHash(current) === withoutHash(target) && target.href.includes("#")) fragmentNavigate(target.href, !!replace);
    else if (/^(https?|file):$/.test(target.protocol)) navigateTo(target.href, !!replace);
  };
  const location = {};
  for (const name of ["origin", "protocol", "host", "hostname", "port", "pathname", "search"]) {
    Object.defineProperty(location, name, { get() { return parts()[name]; }, set(value) {}, enumerable: true, configurable: false });
  }
  Object.defineProperty(location, "href", { get() { return parts().href; }, set(value) { fragmentOnly(String(value)); }, enumerable: true, configurable: false });
  Object.defineProperty(location, "hash", { get() { return parts().hash; }, set(value) { const next = url(); next.hash = value; if (next.href !== parts().href) fragmentNavigate(next.href); }, enumerable: true, configurable: false });
  for (const name of ["assign", "replace"]) {
    Object.defineProperty(location, name, { value: function (next) { fragmentOnly(String(next), name === "replace"); }, writable: false, enumerable: true, configurable: false });
  }
  Object.defineProperty(location, "reload", { value: function () { reloadNow(); }, writable: false, enumerable: true, configurable: false });
  Object.defineProperty(location, "toString", { value: function () { return parts().href; }, writable: false, enumerable: true, configurable: false });
  Object.defineProperty(globalThis, "location", { get() { return location; }, set(value) { fragmentOnly(String(value)); }, enumerable: true, configurable: false });
  Object.defineProperty(Document.prototype, "location", { get() { return this === getDocument() ? location : null; }, set(value) { if (this === getDocument()) fragmentOnly(String(value)); }, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "document", { get: getDocument, set: undefined, enumerable: true, configurable: true });
  for (const name of ["window", "self", "frames"]) {
    Object.defineProperty(globalThis, name, { value: globalThis, writable: true, enumerable: true, configurable: true });
  }
  // The window this one is in, or itself for the top one; and the iframe it is the content of.
  Object.defineProperty(globalThis, "parent", { get() { return parentWindow() ?? globalThis; }, set: undefined, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "top", { get() { let w = globalThis; for (;;) { const p = w.parent; if (p === w) return w; w = p; } }, set: undefined, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "frameElement", { get() { return frameElement(); }, set: undefined, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "length", { get() { return childCount(); }, set: undefined, enumerable: true, configurable: true });
  // window[0] and the like, kept to the frames that are there.
  let indexedFrames = 0;
  setHelper("syncFrames", () => {
    const count = childCount();
    for (let i = count; i < indexedFrames; ++i) delete globalThis[i];
    for (let i = indexedFrames; i < count; ++i) Object.defineProperty(globalThis, i, { get() { return childWindow(i); }, set: undefined, enumerable: true, configurable: true });
    indexedFrames = count;
  });
  Object.defineProperty(globalThis, "opener", { value: null, writable: true, enumerable: true, configurable: true });
  if (!("origin" in globalThis)) Object.defineProperty(globalThis, "origin", { get() { return location.protocol === "about:" ? creatorOrigin() : location.origin; }, set(v) { Object.defineProperty(this, "origin", { value: v, writable: true, enumerable: true, configurable: true }); }, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "getSelection", { value: function getSelection() { return getDocument().getSelection(); }, writable: true, enumerable: true, configurable: true });
  // performance.now(), from the clock the page started on, and animation frames: there is no display to wait for,
  // so a frame is a 16 ms timer.
  const timeOrigin = Date.now();
  {
    // The performance timeline: marks and measures the page makes, and the navigation timing of a page that is not timed in more than its start.
    const now = () => Date.now() - timeOrigin;
    // (What an entry says is read by accessors on its interface's prototype, as in other browsers: the values are kept apart from the object.)
    const slots = Symbol("entry");
    const toPrototype = (entry) => {
      const proto = Object.getPrototypeOf(entry);
      for (const key of Object.keys(entry)) {
        Object.defineProperty(entry[slots], key, { ...Object.getOwnPropertyDescriptor(entry, key), configurable: true });
        delete entry[key];
        if (!Object.getOwnPropertyDescriptor(proto, key)) {
          Object.defineProperty(proto, key, { get() { return this[slots][key]; }, set(value) { Object.defineProperty(this, key, { value, writable: true, enumerable: true, configurable: true }); }, enumerable: true, configurable: true });
        }
      }
    };
    class PerformanceEntry {
      constructor(name, entryType, startTime, duration) {
        Object.defineProperty(this, slots, { value: { name, entryType, startTime, duration } });
      }
      get name() { return this[slots].name; }
      get entryType() { return this[slots].entryType; }
      get startTime() { return this[slots].startTime; }
      get duration() { return this[slots].duration; }
      toJSON() { return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration }; }
    }
    class PerformanceMark extends PerformanceEntry {
      constructor(name, options = {}) { super(String(name), "mark", options.startTime === undefined ? now() : Number(options.startTime), 0); this.detail = options.detail === undefined ? null : options.detail; }
    }
    class PerformanceMeasure extends PerformanceEntry {
      constructor(name, startTime, duration, detail) { super(name, "measure", startTime, duration); this.detail = detail === undefined ? null : detail; }
    }
    const entryListKey = Symbol("entry list");
    class PerformanceObserverEntryList {
      #entries;
      constructor(batch, key) { if (key !== entryListKey) throw new TypeError("Illegal constructor"); this.#entries = batch; }
      getEntries() { return this.#entries.slice(); }
      getEntriesByType(type) { return this.#entries.filter((e) => e.entryType === String(type)); }
      getEntriesByName(name, type) { return this.#entries.filter((e) => e.name === String(name) && (type === undefined || e.entryType === String(type))); }
    }
    class EventCounts extends Map {}
    class PerformanceNavigation {
      constructor() { throw new TypeError("Illegal constructor"); }
      get type() { return 0; }
      get redirectCount() { return 0; }
      toJSON() { return { type: 0, redirectCount: 0 }; }
    }
    for (const [name, value] of Object.entries({ TYPE_NAVIGATE: 0, TYPE_RELOAD: 1, TYPE_BACK_FORWARD: 2, TYPE_RESERVED: 255 })) {
      Object.defineProperty(PerformanceNavigation, name, { value, enumerable: true });
      Object.defineProperty(PerformanceNavigation.prototype, name, { value, enumerable: true });
    }
    const navigationObject = Object.create(PerformanceNavigation.prototype);
    const entries = [];
    const eventCounts = new EventCounts();
    const observers = new Set();
    let flushing = false;
    const note = (entry) => {
      toPrototype(entry);
      entries.push(entry);
      for (const observer of observers) if (observer.types.has(entry.entryType)) observer.queue.push(entry);
      // (Observers are told once the script that made the entry is done.)
      if (!flushing && observers.size) {
        flushing = true;
        queueMicrotask(() => { flushing = false; for (const observer of [...observers]) if (observer.queue.length) observer.flush(); });
      }
    };
    const timing = {};
    for (const name of ["navigationStart", "unloadEventStart", "unloadEventEnd", "redirectStart", "redirectEnd", "fetchStart", "domainLookupStart", "domainLookupEnd", "connectStart", "connectEnd", "secureConnectionStart",
                        "requestStart", "responseStart", "responseEnd", "domLoading", "domInteractive", "domContentLoadedEventStart", "domContentLoadedEventEnd", "domComplete", "loadEventStart", "loadEventEnd"]) {
      timing[name] = name === "unloadEventStart" || name === "unloadEventEnd" || name === "redirectStart" || name === "redirectEnd" || name === "secureConnectionStart" ? 0 : timeOrigin;
    }
    // (The page's process starts after the response is in: the network's own times are a few milliseconds before the first script, in the order a connection has them; the document's come as they happen.)
    for (const [name, at] of [["fetchStart", 1], ["domainLookupStart", 1], ["domainLookupEnd", 1], ["connectStart", 1], ["connectEnd", 1], ["requestStart", 2], ["responseStart", 3], ["responseEnd", 4], ["domLoading", 4]]) timing[name] = timeOrigin + at;
    if (getDocument().URL.startsWith("https:")) timing.secureConnectionStart = timeOrigin + 1;
    for (const name of ["domInteractive", "domContentLoadedEventStart", "domContentLoadedEventEnd", "domComplete", "loadEventStart", "loadEventEnd"]) timing[name] = 0;
    timing.toJSON = () => ({ ...timing });
    const relative = (name) => (timing[name] ? Math.max(0, timing[name] - timeOrigin) : 0);
    // (The interfaces are made after this, in the script of stubs: they ask for what they need to say what an entry does.)
    let timingObject = null;
    Object.defineProperty(globalThis, "__solarEntryShape", { value: {
      toPrototype,
      names(proto, names) {
        for (const name of names) if (!Object.getOwnPropertyDescriptor(proto, name)) Object.defineProperty(proto, name, { get() { const bag = this[slots]; return bag ? bag[name] : undefined; }, enumerable: true, configurable: true });
        if (!Object.getOwnPropertyDescriptor(proto, "toJSON")) Object.defineProperty(proto, "toJSON", { value: function toJSON() { const out = {}; for (const name of ["name", "entryType", "startTime", "duration", ...names]) out[name] = this[name]; return out; }, writable: true, enumerable: true, configurable: true });
      },
      timing(C) {
        const instance = Object.create(C.prototype);
        for (const name of Object.keys(timing)) if (name !== "toJSON") Object.defineProperty(C.prototype, name, { get() { return timing[name]; }, enumerable: true, configurable: true });
        Object.defineProperty(C.prototype, "toJSON", { value: function toJSON() { return { ...timing }; }, writable: true, enumerable: true, configurable: true });
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: "PerformanceTiming", configurable: true });
        timingObject = instance;
      },
    }, configurable: true, enumerable: false });
    // (The size of the document is what its markup comes to once it is complete, counted when a page first asks for it: serializing the whole document as every page
    // loads cost as much as a tenth of the load of a large one, for a number few pages read.)
    let documentBytes = 0, measurePending = false;
    const bytes = () => {
      if (measurePending) { measurePending = false; try { documentBytes = getDocument().documentElement.outerHTML.length; } catch (e) {} }
      return documentBytes;
    };
    const navigationEntry = Object.assign(new PerformanceEntry(getDocument().URL, "navigation", 0, 0), { initiatorType: "navigation", type: "navigate", redirectCount: 0, nextHopProtocol: getDocument().URL.startsWith("https:") ? "h2" : "http/1.1",
      renderBlockingStatus: "non-blocking", responseStatus: 200, deliveryType: "", contentType: "text/html", workerStart: 0, activationStart: 0, criticalCHRestart: 0, serverTiming: [], notRestoredReasons: null });
    for (const [field, source] of [["redirectStart", "redirectStart"], ["redirectEnd", "redirectEnd"], ["fetchStart", "fetchStart"], ["domainLookupStart", "domainLookupStart"], ["domainLookupEnd", "domainLookupEnd"], ["connectStart", "connectStart"],
                                   ["connectEnd", "connectEnd"], ["secureConnectionStart", "secureConnectionStart"], ["requestStart", "requestStart"], ["responseStart", "responseStart"], ["responseEnd", "responseEnd"], ["unloadEventStart", "unloadEventStart"],
                                   ["unloadEventEnd", "unloadEventEnd"], ["domInteractive", "domInteractive"], ["domContentLoadedEventStart", "domContentLoadedEventStart"], ["domContentLoadedEventEnd", "domContentLoadedEventEnd"],
                                   ["domComplete", "domComplete"], ["loadEventStart", "loadEventStart"], ["loadEventEnd", "loadEventEnd"]]) {
      Object.defineProperty(navigationEntry, field, { get() { return relative(source); }, enumerable: true, configurable: true });
    }
    for (const [field, get] of [["duration", () => relative("loadEventEnd")], ["transferSize", () => (bytes() ? documentBytes + 300 : 0)], ["encodedBodySize", bytes], ["decodedBodySize", bytes]]) {
      Object.defineProperty(navigationEntry, field, { get, enumerable: true, configurable: true });
    }
    {
      // The document's own times, stamped as its events happen.
      const doc = getDocument();
      const stamp = (name) => { if (!timing[name]) timing[name] = Date.now(); };
      const measured = () => { if (!documentBytes) measurePending = true; };
      const complete = () => { measured(); stamp("domComplete"); };
      if (doc.readyState === "loading") {
        doc.addEventListener("readystatechange", () => { if (doc.readyState === "interactive") stamp("domInteractive"); else if (doc.readyState === "complete") complete(); }, true);
        doc.addEventListener("DOMContentLoaded", () => { stamp("domInteractive"); stamp("domContentLoadedEventStart"); setTimeout(() => stamp("domContentLoadedEventEnd"), 0); }, true);
      } else {
        for (const name of ["domInteractive", "domContentLoadedEventStart", "domContentLoadedEventEnd"]) stamp(name);
        if (doc.readyState === "complete") complete();
      }
      try { globalThis.addEventListener("load", () => { complete(); stamp("loadEventStart"); setTimeout(() => stamp("loadEventEnd"), 0); }, true); } catch (e) {}
    }
    // The timeline opens with the document's own entry and how it was shown when it began.
    entries.push(navigationEntry, Object.assign(new PerformanceEntry("visible", "visibility-state", 0, 0)));
    const timeFor = (value) => {
      if (value === undefined) return now();
      if (typeof value === "number") return value;
      const named = entries.slice().reverse().find((e) => e.entryType === "mark" && e.name === String(value));
      if (named) return named.startTime;
      if (String(value) in timing) return timing[String(value)] - timeOrigin;
      throw new DOMException("The mark '" + value + "' does not exist.", "SyntaxError");
    };
    // A fetch or a request of a script that is done (what the page's own scripts ask of the network): Resource Timing has an entry of it. (Not the timings of the connection, which the page's process does not see.)
    Object.defineProperty(globalThis, "__solarNoteResource", { value: (name, initiatorType, duration, size, status) => {
      const end = now();
      // (A request of XMLHttpRequest that is made by a fetch of the program has the entry that fetch made: it is the request's, not another's.)
      if (initiatorType === "xmlhttprequest") {
        const last = entries[entries.length - 1];
        if (last && last.entryType === "resource" && last.initiatorType === "fetch" && last.name === String(name)) { last.initiatorType = "xmlhttprequest"; return; }
      }
      const entry = Object.assign(new PerformanceEntry(String(name), "resource", Math.max(0, end - duration), duration), {
        initiatorType, nextHopProtocol: String(name).startsWith("https:") ? "h2" : "http/1.1", renderBlockingStatus: "non-blocking", responseStatus: status, transferSize: size + 300, encodedBodySize: size, decodedBodySize: size, deliveryType: "", contentType: "", workerStart: 0,
        redirectStart: 0, redirectEnd: 0, fetchStart: Math.max(0, end - duration), domainLookupStart: Math.max(0, end - duration), domainLookupEnd: Math.max(0, end - duration), connectStart: Math.max(0, end - duration), connectEnd: Math.max(0, end - duration),
        secureConnectionStart: Math.max(0, end - duration), requestStart: Math.max(0, end - duration), responseStart: end, responseEnd: end,
      });
      if (globalThis.PerformanceResourceTiming) Object.setPrototypeOf(entry, globalThis.PerformanceResourceTiming.prototype);
      note(entry);
    }, enumerable: false, configurable: true });
    {
      // Paint Timing and Largest Contentful Paint: there is a frame once the document has been parsed, and its first content paints when there is some (text, a picture, a canvas...).
      const doc = getDocument();
      // (The page wraps these to see who calls them, and this looking is the browser's own: the ones there were before the page's scripts are used.)
      // (They are taken when every script of the program is in place, which is after this one.)
      let findOne, findAll, makeWalker, step, boxOf, Watcher, watch, unwatch, largestNative;
      Object.defineProperty(globalThis, "__solarTakePaintTools", { value: () => {
        findOne = Element.prototype.querySelector; findAll = Element.prototype.querySelectorAll; makeWalker = Document.prototype.createTreeWalker; step = TreeWalker.prototype.nextNode; boxOf = Element.prototype.getBoundingClientRect;
        Watcher = globalThis.MutationObserver; watch = Watcher && Watcher.prototype.observe; unwatch = Watcher && Watcher.prototype.disconnect;
        largestNative = globalThis.__solarLargestContent; delete globalThis.__solarLargestContent;
      }, configurable: true });
      const hasContent = () => {
        const body = doc.body;
        if (!body) return false;
        if (findOne.call(body, "img, svg, canvas, video, picture, input, button, iframe")) return true;
        try {
          const walker = makeWalker.call(doc, body, 4);
          for (let node, seen = 0; (node = step.call(walker)) && seen < 4000; seen++) {
            const parent = node.parentElement;
            if (parent && /^(SCRIPT|STYLE|NOSCRIPT|TEMPLATE|TITLE)$/.test(parent.tagName)) continue;
            if (node.data.trim()) return true;
          }
        } catch (e) { return true; }
        return false;
      };
      const largest = () => {
        let best = null, area = 0;
        const body = doc.body;
        if (!body) return null;
        if (largestNative) {
          const found = largestNative(body, innerWidth, innerHeight);
          return found ? { element: found[0], size: found[1] } : null;
        }
        for (const element of findAll.call(body, "img, video, svg, canvas, h1, h2, h3, p, a, li, td, span, div")) {
          if (element.children.length && !/^(IMG|VIDEO|SVG|CANVAS)$/i.test(element.tagName)) continue;
          if (!/^(IMG|VIDEO|SVG|CANVAS)$/i.test(element.tagName) && !element.textContent.trim()) continue;
          const box = boxOf.call(element);
          const visible = Math.max(0, Math.min(box.right, innerWidth) - Math.max(box.left, 0)) * Math.max(0, Math.min(box.bottom, innerHeight) - Math.max(box.top, 0));
          if (visible > area) { area = visible; best = element; }
        }
        return best ? { element: best, size: Math.round(area) } : null;
      };
      let painted = false, contentful = false, frames = 0;
      const frame = () => {
        waiting = false;
        const at = now();
        if (!painted) {
          painted = true;
          const first = Object.assign(new PerformanceEntry("first-paint", "paint", at, 0), {});
          if (globalThis.PerformancePaintTiming) Object.setPrototypeOf(first, globalThis.PerformancePaintTiming.prototype);
          note(first);
        }
        if (!contentful && hasContent()) {
          contentful = true;
          const first = new PerformanceEntry("first-contentful-paint", "paint", at, 0);
          if (globalThis.PerformancePaintTiming) Object.setPrototypeOf(first, globalThis.PerformancePaintTiming.prototype);
          note(first);
          const candidate = largest();
          if (candidate) {
            const element = candidate.element;
            const lcp = Object.assign(new PerformanceEntry("", "largest-contentful-paint", at, 0), { renderTime: at, loadTime: 0, size: candidate.size, id: element.id || "", url: element.currentSrc || element.src || "", element });
            if (globalThis.LargestContentfulPaint) Object.setPrototypeOf(lcp, globalThis.LargestContentfulPaint.prototype);
            note(lcp);
          }
        }
        if (contentful) {
          if (watcher) { unwatch.call(watcher); watcher = null; }
          return;
        }
        // Whether there is content depends on the document's nodes alone: it is looked at again at the frame after they change, not at every frame (a page with nothing to show for
        // a while asked for a frame, and walked its document, sixty times a second, and the loop of the program never went quiet).
        if (!watcher && Watcher) {
          watcher = new Watcher(() => { if (!waiting && !contentful) { waiting = true; ownFrame(frame); } });
          watch.call(watcher, doc, { childList: true, subtree: true, characterData: true });
        } else if (!Watcher && ++frames < 300) {
          waiting = true;
          ownFrame(frame);
        }
      };
      let watcher = null, waiting = false;
      const start = () => { waiting = true; ownFrame(frame); };
      if (doc.readyState === "loading") doc.addEventListener("DOMContentLoaded", start, { once: true }); else queueMicrotask(start);
      // The first input: the first press of a key or a button of the pointer, as the page was told of it.
      let firstInput = false;
      for (const type of ["pointerdown", "keydown", "mousedown"]) {
        globalThis.addEventListener(type, (event) => {
          if (firstInput || !event.isTrusted) return;
          firstInput = true;
          const entry = Object.assign(new PerformanceEntry(event.type, "first-input", event.timeStamp, 8), { processingStart: now(), processingEnd: now(), cancelable: event.cancelable, interactionId: 0, target: event.target });
          if (globalThis.PerformanceEventTiming) Object.setPrototypeOf(entry, globalThis.PerformanceEventTiming.prototype);
          note(entry);
        }, true);
      }
    }
    let resourceBufferFull = null;
    class Performance extends EventTarget {
      get timeOrigin() { return timeOrigin; }
      get timing() { return timingObject || timing; }
      get navigation() { return navigationObject; }
      get onresourcetimingbufferfull() { return resourceBufferFull; }
      set onresourcetimingbufferfull(handler) { resourceBufferFull = typeof handler === "function" ? handler : null; }
      get memory() { return { jsHeapSizeLimit: 2172649472, totalJSHeapSize: 20000000, usedJSHeapSize: 16000000 }; }
      get eventCounts() { return eventCounts; }
      now() { return now(); }
      mark(name, options) { const mark = new PerformanceMark(name, options); note(mark); return mark; }
      measure(name, startOrOptions, end) {
        let start = 0, finish = now(), detail;
        if (startOrOptions && typeof startOrOptions === "object") {
          if (startOrOptions.start !== undefined) start = timeFor(startOrOptions.start);
          if (startOrOptions.end !== undefined) finish = timeFor(startOrOptions.end);
          else if (startOrOptions.duration !== undefined) finish = start + startOrOptions.duration;
          detail = startOrOptions.detail;
        } else {
          if (startOrOptions !== undefined) start = timeFor(startOrOptions);
          if (end !== undefined) finish = timeFor(end);
        }
        const measure = new PerformanceMeasure(String(name), start, finish - start, detail);
        note(measure);
        return measure;
      }
      getEntries() { return entries.slice(); }
      getEntriesByType(type) { return entries.filter((e) => e.entryType === type); }
      getEntriesByName(name, type) { return entries.filter((e) => e.name === name && (type === undefined || e.entryType === type)); }
      clearMarks(name) { for (let i = entries.length - 1; i >= 0; i--) if (entries[i].entryType === "mark" && (name === undefined || entries[i].name === name)) entries.splice(i, 1); }
      clearMeasures(name) { for (let i = entries.length - 1; i >= 0; i--) if (entries[i].entryType === "measure" && (name === undefined || entries[i].name === name)) entries.splice(i, 1); }
      clearResourceTimings() {}
      setResourceTimingBufferSize() {}
      toJSON() { return { timeOrigin, timing: timing.toJSON() }; }
    }
    class PerformanceObserver {
      constructor(callback) { this.callback = callback; this.types = new Set(); this.queue = []; }
      observe(options = {}) {
        const types = options.entryTypes || (options.type ? [options.type] : []);
        for (const type of types) if (PerformanceObserver.supportedEntryTypes.includes(type)) this.types.add(type);
        observers.add(this);
        if (options.buffered) {
          for (const entry of entries) if (this.types.has(entry.entryType)) this.queue.push(entry);
        }
        if (this.queue.length) queueMicrotask(() => this.flush());
      }
      flush() { const batch = this.queue.splice(0); if (batch.length && observers.has(this)) this.callback(new PerformanceObserverEntryList(batch, entryListKey), this); }
      disconnect() { observers.delete(this); this.queue = []; }
      takeRecords() { return this.queue.splice(0); }
      static get supportedEntryTypes() { return ["element", "first-input", "largest-contentful-paint", "layout-shift", "longtask", "mark", "measure", "navigation", "paint", "resource", "visibility-state"]; }
    }
    for (const [name, value] of [["PerformanceEntry", PerformanceEntry], ["PerformanceMark", PerformanceMark], ["PerformanceMeasure", PerformanceMeasure], ["Performance", Performance], ["PerformanceObserver", PerformanceObserver], ["PerformanceObserverEntryList", PerformanceObserverEntryList], ["EventCounts", EventCounts], ["PerformanceNavigation", PerformanceNavigation]]) {
      Object.defineProperty(globalThis, name, { value, writable: true, enumerable: false, configurable: true });
    }
    Object.defineProperty(globalThis, "performance", { value: new Performance(), writable: true, enumerable: true, configurable: true });
  }
  if (typeof navigator === "undefined") {
    const navigator = { userAgent: "__SOLAR_USER_AGENT__", appName: "Netscape", appVersion: "__SOLAR_APP_VERSION__", appCodeName: "Mozilla", platform: "__SOLAR_PLATFORM__", product: "Gecko", productSub: "20030107", vendor: "", vendorSub: "", language: "en-US", languages: Object.freeze(["en-US"]), onLine: true, cookieEnabled: true, hardwareConcurrency: 4, webdriver: false, maxTouchPoints: 0, doNotTrack: null, pdfViewerEnabled: false };
    Object.defineProperty(navigator, Symbol.toStringTag, { value: "Navigator", configurable: true });
    Object.defineProperty(globalThis, "navigator", { value: navigator, writable: true, enumerable: true, configurable: true });
  }
  const frames = new Map();
  let nextFrame = 1;
  let frameTimer = null;
  // What the animations do on a frame, before the callbacks run: update, finish the frame, and whether another is wanted.
  const animationFrame = { run: null, end: null, wants: null };
  const scheduleFrame = () => {
    if (frameBusy) frameAgain = true;
    else if (frameTimer === null) frameTimer = ownTimeout(runFrame, 16);
  };
  const reportLater = (error) => ownTimeout(() => { throw error; }, 0);
  let frameBusy = false;
  // (A frame asked for while one runs, by what its steps or the jobs between them started (a transition the page set at a transitionend), is the next one: it was dropped, and
  // the page waited for a frame that never came, unless something else, such as the paint timing that looked at every frame, kept them coming.)
  let frameAgain = false;
  // Other steps of "update the rendering" (layout's: the events of content-visibility: auto), which run before the animations.
  const frameSteps = [];
  const frameEndSteps = [];
  function runFrame() {
    frameTimer = null;
    frameBusy = true;
    const now = performance.now();
    for (const step of frameSteps) { try { step(now); } catch (error) { reportLater(error); } }
    if (animationFrame.run) { try { animationFrame.run(now); } catch (error) { reportLater(error); } }
    // The promise jobs and the events of the animations have their turn before the callbacks do.
    ownTimeout(() => runCallbacks(now), 0);
  }
  function runCallbacks(now) {
    const callbacks = [...frames.values()];
    frames.clear();
    for (const callback of callbacks) {
      try { callback(now); } catch (error) { reportLater(error); }
    }
    // The rest of "update the rendering", after the callbacks: observers of size and intersection.
    for (const step of frameEndSteps) { try { step(now); } catch (error) { reportLater(error); } }
    // Whether another frame is wanted is seen at the time of this one: the animations are running or not as of it.
    const more = frameAgain || frames.size > 0 || (animationFrame.wants && animationFrame.wants());
    frameAgain = false;
    if (animationFrame.end) animationFrame.end();
    frameBusy = false;
    if (more) scheduleFrame();
  }
  // The scroll event: the page was scrolled (by the user, by a script, by a link to a fragment): at the next frame, before the animation callbacks, the document is told (the window hears it as it
  // bubbles). The window is told by the program (__solarScrolled), which is what sees the position change; nothing here asks the position until the frame, and a frame in which it did not
  // change fires none. (YouTube's page header moves itself on the scroll event: with none it stayed where the page was before the scroll.)
  let scrollSent = [0, 0];
  let scrollQueued = false;
  Object.defineProperty(globalThis, "__solarScrolled", { value: function () { if (!scrollQueued) { scrollQueued = true; scheduleFrame(); } }, configurable: true });
  frameSteps.push(() => {
    if (!scrollQueued) return;
    scrollQueued = false;
    const x = globalThis.scrollX, y = globalThis.scrollY;
    if (x === scrollSent[0] && y === scrollSent[1]) return;
    scrollSent = [x, y];
    document.dispatchEvent(new Event("scroll", { bubbles: true }));
  });
  // An element's scroll event, which does not bubble: also at the next frame, once however far it went.
  const scrolledElements = new Set();
  Object.defineProperty(globalThis, "__solarElementScrolled", { value: function (element) { scrolledElements.add(element); scheduleFrame(); }, configurable: true });
  frameSteps.push(() => {
    if (!scrolledElements.size) return;
    const elements = [...scrolledElements];
    scrolledElements.clear();
    for (const element of elements) element.dispatchEvent(new Event("scroll"));
  });
  Object.defineProperty(globalThis, "__solarAddFrameEndStep", { value: function (step) { frameEndSteps.push(step); }, configurable: true });
  Object.defineProperty(globalThis, "__solarAddFrameStep", { value: function (step) { frameSteps.push(step); }, configurable: true });
  Object.defineProperty(globalThis, "__solarFrameHook", { value: function (run, end, wants) {
    animationFrame.run = run; animationFrame.end = end; animationFrame.wants = wants;
    return scheduleFrame;
  }, configurable: true });
  Object.defineProperty(globalThis, "requestAnimationFrame", { value: ownFrame = function requestAnimationFrame(callback) {
    if (typeof callback !== "function") throw new TypeError("Failed to execute 'requestAnimationFrame' on 'Window': The callback provided as parameter 1 is not a function.");
    const handle = nextFrame++;
    frames.set(handle, callback);
    scheduleFrame();
    return handle;
  }, writable: true, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "cancelAnimationFrame", { value: function cancelAnimationFrame(handle) {
    frames.delete(handle);
  }, writable: true, enumerable: true, configurable: true });
  for (const name of ["addEventListener", "removeEventListener", "dispatchEvent"]) {
    const method = EventTarget.prototype[name];
    Object.defineProperty(globalThis, name, { value: function (...args) { return method.apply(target, args); }, writable: true, enumerable: true, configurable: true });
  }
  // onload and the like: the handler is a listener on the window.
  const windowHandlerResets = [];
  setHelper("eraseWindowHandlers", () => { for (const reset of windowHandlerResets) reset(); });
  for (const type of ["load", "error", "message", "hashchange", "popstate", "pageshow", "pagehide", "unload", "beforeunload", "resize", "scroll", "focus", "blur", "storage"]) {
    let handler = null;
    let listener = null;
    windowHandlerResets.push(() => { handler = null; listener = null; });
    Object.defineProperty(globalThis, "on" + type, {
      get() { return handler; },
      set(value) {
        handler = typeof value === "function" ? value : null;
        if (!listener) {
          listener = (event) => {
            if (!handler) return;
            if (type === "error" && typeof ErrorEvent === "function" && event instanceof ErrorEvent) {
              // window.onerror is called with the parts of the error, and cancels the report by returning true.
              if (handler.call(globalThis, event.message, event.filename, event.lineno, event.colno, event.error) === true) event.preventDefault();
            } else {
              handler.call(globalThis, event);
            }
          };
          target.addEventListener(type, listener);
        }
      },
      enumerable: true,
      configurable: true,
    });
  }
})();
)JS";

// Interfaces and members a page tests for or calls and that this program has no behaviour behind: they exist so that
// the check passes the way it does in a browser that lacks the feature (a canvas that has no context, a media element
// that cannot play, a permission that is denied), and a page that feature-detects takes its other path.
const char* const kStubScript = R"JS(
(function () {
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const defineGlobal = (name, value) => { if (typeof globalThis[name] === "undefined") define(globalThis, name, value); };
  const ensure = (target, name, value) => { if (target && !(name in target)) define(target, name, value); };
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const rect = () => (typeof DOMRect === "function" ? new DOMRect(0, 0, 0, 0) : { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 });

  if (typeof MouseEvent === "function" && typeof PointerEvent === "undefined") {
    const defaults = { pointerId: 0, width: 1, height: 1, pressure: 0, tangentialPressure: 0, tiltX: 0, tiltY: 0, twist: 0, pointerType: "", isPrimary: false };
    const kept = new WeakMap();
    class PointerEvent extends MouseEvent {
      constructor(type, init = {}) {
        super(type, init);
        const values = {};
        for (const key of Object.keys(defaults)) values[key] = init[key] === undefined ? defaults[key] : init[key];
        values.altitudeAngle = init.altitudeAngle === undefined ? Math.PI / 2 : init.altitudeAngle;
        values.azimuthAngle = init.azimuthAngle === undefined ? 0 : init.azimuthAngle;
        values.persistentDeviceId = init.persistentDeviceId === undefined ? 0 : init.persistentDeviceId;
        kept.set(this, values);
      }
      getCoalescedEvents() { return this.isTrusted && this.type === "pointermove" ? [this] : []; }
      getPredictedEvents() { return []; }
    }
    for (const key of [...Object.keys(defaults), "altitudeAngle", "azimuthAngle", "persistentDeviceId"]) Object.defineProperty(PointerEvent.prototype, key, { get() { return kept.get(this)[key]; }, enumerable: true, configurable: true });
    define(globalThis, "PointerEvent", PointerEvent);
  }
  if (typeof ClipboardEvent === "undefined") {
    class ClipboardEvent extends Event {
      constructor(type, init = {}) { super(type, init); Object.defineProperty(this, "clipboardData", { value: init.clipboardData === undefined ? null : init.clipboardData, enumerable: true, configurable: true }); }
    }
    define(globalThis, "ClipboardEvent", ClipboardEvent);
  }

  defineGlobal("PerformanceTiming", class PerformanceTiming { constructor() { illegal(); } });
  if (typeof PerformanceEntry === "function") {
    for (const name of ["PerformanceResourceTiming", "PerformanceNavigationTiming"]) {
      defineGlobal(name, class extends PerformanceEntry { constructor() { super(); illegal(); } });
      Object.defineProperty(globalThis[name], "name", { value: name, configurable: true });
    }
    // The second extends the first, as the specification has it.
    if (!(PerformanceNavigationTiming.prototype instanceof PerformanceResourceTiming)) Object.setPrototypeOf(PerformanceNavigationTiming.prototype, PerformanceResourceTiming.prototype);
    {
      const tools = globalThis.__solarEntryShape;
      const navigation = performance.getEntriesByType("navigation")[0];
      if (navigation) { Object.setPrototypeOf(navigation, PerformanceNavigationTiming.prototype); tools.toPrototype(navigation); }
      tools.names(PerformanceResourceTiming.prototype, ["connectEnd", "connectStart", "contentEncoding", "contentType", "decodedBodySize", "deliveryType", "domainLookupEnd", "domainLookupStart", "encodedBodySize", "fetchStart",
        "finalResponseHeadersStart", "firstInterimResponseStart", "initiatorType", "nextHopProtocol", "redirectEnd", "redirectStart", "renderBlockingStatus", "requestStart", "responseEnd", "responseStart", "responseStatus",
        "secureConnectionStart", "serverTiming", "transferSize", "workerCacheLookupStart", "workerFinalSourceType", "workerMatchedSourceType", "workerRouterEvaluationStart", "workerStart"]);
      tools.names(PerformanceNavigationTiming.prototype, ["activationStart", "criticalCHRestart", "domComplete", "domContentLoadedEventEnd", "domContentLoadedEventStart", "domInteractive", "loadEventEnd", "loadEventStart", "notRestoredReasons", "redirectCount",
        "type", "unloadEventEnd", "unloadEventStart"]);
      tools.timing(PerformanceTiming);
    }
    delete globalThis.__solarEntryShape;
  }

  defineGlobal("SVGAnimatedString", class SVGAnimatedString { constructor() { illegal(); } get baseVal() { return ""; } set baseVal(v) {} get animVal() { return ""; } });
  // ElementCSSInlineStyle is on SVG elements too (and MathML's): the accessor of HTMLElement serves any element.
  for (const name of ["SVGElement", "MathMLElement"]) {
    const target = typeof globalThis[name] === "function" ? globalThis[name].prototype : null;
    const style = typeof HTMLElement === "function" ? Object.getOwnPropertyDescriptor(HTMLElement.prototype, "style") : null;
    if (target && style && !Object.getOwnPropertyDescriptor(target, "style")) Object.defineProperty(target, "style", style);
  }
  if (typeof SVGElement === "function") {
  }

  // Canvas: no context is made (getContext returns null, as for a type the browser does not support).
  defineGlobal("ImageData", class ImageData {
    constructor(a, b, c) {
      const data = a instanceof Uint8ClampedArray ? a : null;
      const width = data ? b : a, height = data ? (c === undefined ? data.length / 4 / width : c) : b;
      if (!(width > 0) || !(height > 0)) throw new DOMException("The source width is zero or not a number.", "IndexSizeError");
      define(this, "width", width); define(this, "height", height); define(this, "data", data || new Uint8ClampedArray(width * height * 4)); define(this, "colorSpace", "srgb");
    }
  });
  // (Path2D and CanvasRenderingContext2D, with the rest of canvas, are src/web-api/js/canvas.js's, where the window program has the drawing; without it there is no context.)
  if (typeof HTMLCanvasElement === "function") {
    ensure(HTMLCanvasElement.prototype, "getContext", function getContext() { return null; });
    ensure(HTMLCanvasElement.prototype, "toDataURL", function toDataURL() { return "data:,"; });
    ensure(HTMLCanvasElement.prototype, "toBlob", function toBlob(callback) { setTimeout(() => callback(null), 0); });
  }

  // Media: a player that cannot play anything. The elements sit under HTMLMediaElement, which they lacked.
  if (typeof HTMLMediaElement === "undefined" && typeof HTMLElement === "function") {
    function HTMLMediaElement() { illegal(); }
    HTMLMediaElement.prototype = Object.create(HTMLElement.prototype, { constructor: { value: HTMLMediaElement, writable: true, configurable: true } });
    const members = {
      load() {},
      pause() {},
      play() { return Promise.reject(new DOMException("The element has no supported sources.", "NotSupportedError")); },
      canPlayType() { return ""; },
      addTextTrack() { return null; },
      paused: { get() { return true; } },
      ended: { get() { return false; } },
      seeking: { get() { return false; } },
      readyState: { get() { return 0; } },
      networkState: { get() { return 0; } },
      duration: { get() { return NaN; } },
      error: { get() { return null; } },
      buffered: { get() { return { length: 0, start() { throw new DOMException("Index out of range.", "IndexSizeError"); }, end() { throw new DOMException("Index out of range.", "IndexSizeError"); } }; } },
      currentTime: { get() { return 0; }, set(v) {} },
      volume: { get() { return 1; }, set(v) {} },
      muted: { get() { return false; }, set(v) {} },
      playbackRate: { get() { return 1; }, set(v) {} },
    };
    for (const [name, member] of Object.entries(members)) {
      Object.defineProperty(HTMLMediaElement.prototype, name, typeof member === "function" ? { value: member, writable: true, enumerable: true, configurable: true } : { ...member, enumerable: true, configurable: true });
    }
    for (const [name, value] of Object.entries({ NETWORK_EMPTY: 0, NETWORK_IDLE: 1, NETWORK_LOADING: 2, NETWORK_NO_SOURCE: 3, HAVE_NOTHING: 0, HAVE_METADATA: 1, HAVE_CURRENT_DATA: 2, HAVE_FUTURE_DATA: 3, HAVE_ENOUGH_DATA: 4 })) {
      Object.defineProperty(HTMLMediaElement, name, { value, enumerable: true });
      Object.defineProperty(HTMLMediaElement.prototype, name, { value, enumerable: true });
    }
    define(globalThis, "HTMLMediaElement", HTMLMediaElement);
    // The elements sit under it by their prototypes; their constructors are left as they are.
    for (const name of ["HTMLVideoElement", "HTMLAudioElement"]) {
      if (typeof globalThis[name] === "function") Object.setPrototypeOf(globalThis[name].prototype, HTMLMediaElement.prototype);
    }
  }

  defineGlobal("Notification", class Notification extends EventTarget {
    constructor(title, options = {}) { super(); define(this, "title", String(title)); define(this, "body", options.body === undefined ? "" : String(options.body)); }
    close() {}
    static get permission() { return "denied"; }
    static requestPermission(callback) { if (typeof callback === "function") callback("denied"); return Promise.resolve("denied"); }
  });

  if (typeof navigator !== "undefined") {
    ensure(navigator, "javaEnabled", function javaEnabled() { return false; });
    ensure(navigator, "vibrate", function vibrate() { return false; });
    ensure(navigator, "share", function share() { return Promise.reject(new DOMException("Share canceled", "AbortError")); });
    ensure(navigator, "canShare", function canShare() { return false; });
    // The plugins and mime types of a browser that has a PDF viewer (https://html.spec.whatwg.org/multipage/system-state.html#pdf-viewing-support): five viewers, each with the two types.
    {
      const make = (name, proto, fn) => { const C = ({ [name]: class { constructor() { throw new TypeError("Illegal constructor"); } } })[name]; Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true }); Object.defineProperty(globalThis, name, { value: C, writable: true, configurable: true }); return C; };
      const Plugin = make("Plugin"), MimeType = make("MimeType"), PluginArray = make("PluginArray"), MimeTypeArray = make("MimeTypeArray");
      const viewers = ["PDF Viewer", "Chrome PDF Viewer", "Chromium PDF Viewer", "Microsoft Edge PDF Viewer", "WebKit built-in PDF"];
      const types = [["application/pdf", "Portable Document Format", "pdf"], ["text/pdf", "Portable Document Format", "pdf"]];
      const mimeTypes = types.map(([type, description, suffixes]) => { const m = Object.create(MimeType.prototype); Object.defineProperties(m, { type: { value: type, enumerable: true }, description: { value: description, enumerable: true }, suffixes: { value: suffixes, enumerable: true } }); return m; });
      const plugins = viewers.map((name) => {
        const p = Object.create(Plugin.prototype);
        Object.defineProperties(p, { name: { value: name, enumerable: true }, filename: { value: "internal-pdf-viewer", enumerable: true }, description: { value: "Portable Document Format", enumerable: true }, length: { value: mimeTypes.length, enumerable: true } });
        mimeTypes.forEach((m, i) => Object.defineProperty(p, i, { value: m, enumerable: true }));
        return p;
      });
      for (const m of mimeTypes) Object.defineProperty(m, "enabledPlugin", { value: plugins[0], enumerable: true });
      Object.defineProperties(Plugin.prototype, { item: { value: function item(i) { return this[i] || null; }, writable: true, configurable: true }, namedItem: { value: function namedItem(n) { for (let i = 0; i < this.length; i++) if (this[i].type === n) return this[i]; return null; }, writable: true, configurable: true } });
      const list = (C, items, key) => {
        const a = Object.create(C.prototype);
        Object.defineProperty(a, "length", { value: items.length, enumerable: true });
        items.forEach((x, i) => Object.defineProperty(a, i, { value: x, enumerable: true }));
        Object.defineProperties(C.prototype, { item: { value: function item(i) { return this[i] || null; }, writable: true, configurable: true }, namedItem: { value: function namedItem(n) { for (let i = 0; i < this.length; i++) if (this[i][key] === n) return this[i]; return null; }, writable: true, configurable: true }, [Symbol.iterator]: { value: function () { return Array.prototype[Symbol.iterator].call(this); }, writable: true, configurable: true } });
        return a;
      };
      Object.defineProperty(PluginArray.prototype, "refresh", { value: function refresh() {}, writable: true, configurable: true });
      if (!("plugins" in navigator)) Object.defineProperty(navigator, "plugins", { value: list(PluginArray, plugins, "name"), enumerable: true, configurable: true });
      if (!("mimeTypes" in navigator)) Object.defineProperty(navigator, "mimeTypes", { value: list(MimeTypeArray, mimeTypes, "type"), enumerable: true, configurable: true });
      if (!("pdfViewerEnabled" in navigator)) Object.defineProperty(navigator, "pdfViewerEnabled", { value: true, enumerable: true, configurable: true });
    }
    ensure(navigator, "getGamepads", function getGamepads() { return [null, null, null, null]; });
    if (!("geolocation" in navigator)) {
      const denied = () => ({ code: 1, message: "User denied Geolocation", PERMISSION_DENIED: 1, POSITION_UNAVAILABLE: 2, TIMEOUT: 3 });
      Object.defineProperty(navigator, "geolocation", { value: {
        getCurrentPosition(success, failure) { if (typeof failure === "function") setTimeout(() => failure(denied()), 0); },
        watchPosition(success, failure) { if (typeof failure === "function") setTimeout(() => failure(denied()), 0); return 1; },
        clearWatch() {},
      }, enumerable: true, configurable: true });
    }
  }

  // document.all: every element, live. A browser's is a special object that reads as undefined (typeof, truthiness, == null) and is still not
  // === undefined; this engine has no such object, so it is an ordinary collection. What matters is that it is not undefined: Polymer's resin
  // (YouTube's templates) asks `value === document.all` for the value of every binding and, with document.all undefined, took every undefined
  // value (`hidden="[[data.hideContents]]"`) for it and sanitized it into the string "zClosurez": the results of a search stayed hidden.
  if (typeof Document === "function" && !("all" in Document.prototype)) {
    const allOf = new WeakMap();
    Object.defineProperty(Document.prototype, "all", { get() { let all = allOf.get(this); if (!all) { all = this.getElementsByTagName("*"); allOf.set(this, all); } return all; }, enumerable: true, configurable: true });
  }
  if (typeof Document === "function" && !Object.getOwnPropertyDescriptor(Document.prototype, "domain")) {
    Object.defineProperty(Document.prototype, "domain", { get() { return location.hostname; }, set(value) {}, enumerable: true, configurable: true });
  }
  if (!("isSecureContext" in globalThis)) {
    Object.defineProperty(globalThis, "isSecureContext", { get() { const at = location.protocol === "about:" && origin !== "null" ? new URL(origin) : location; return at.protocol === "https:" || at.protocol === "file:" || at.hostname === "localhost" || at.hostname === "127.0.0.1"; }, set: undefined, enumerable: true, configurable: true });
  }
  if (!("crossOriginIsolated" in globalThis)) Object.defineProperty(globalThis, "crossOriginIsolated", { value: false, enumerable: true, configurable: true });
  defineGlobal("CryptoKey", class CryptoKey { constructor() { illegal(); } });
  // The window's dialogs and window management, as a browser that shows none of them answers: nothing is shown, a confirm is declined.
  ensure(globalThis, "alert", function alert() {});
  ensure(globalThis, "confirm", function confirm() { return false; });
  ensure(globalThis, "prompt", function prompt() { return null; });
  ensure(globalThis, "print", function print() {});
  ensure(globalThis, "stop", function stop() {});
  for (const name of ["moveTo", "moveBy", "resizeTo", "resizeBy"]) ensure(globalThis, name, function () {});
  if (!("closed" in globalThis)) Object.defineProperty(globalThis, "closed", { get() { return false; }, enumerable: true, configurable: true });
  if (!("name" in globalThis)) { let windowName = ""; Object.defineProperty(globalThis, "name", { get() { return windowName; }, set(v) { windowName = String(v); }, enumerable: true, configurable: true }); }
  if (!("status" in globalThis)) { let windowStatus = ""; Object.defineProperty(globalThis, "status", { get() { return windowStatus; }, set(v) { windowStatus = String(v); }, enumerable: true, configurable: true }); }
  ensure(globalThis, "reportError", function reportError(error) {
    if (arguments.length === 0) throw new TypeError("Failed to execute 'reportError' on 'Window': 1 argument required, but only 0 present.");
    setTimeout(() => { throw error; }, 0);
  });
  if (typeof navigator !== "undefined" && typeof Navigator === "undefined") {
    class Navigator { constructor() { illegal(); } }
    define(globalThis, "Navigator", Navigator);
    Object.setPrototypeOf(navigator, Navigator.prototype);
  }
  if (typeof MediaError === "undefined") {
    class MediaError { constructor() { illegal(); } }
    for (const [name, value] of Object.entries({ MEDIA_ERR_ABORTED: 1, MEDIA_ERR_NETWORK: 2, MEDIA_ERR_DECODE: 3, MEDIA_ERR_SRC_NOT_SUPPORTED: 4 })) {
      Object.defineProperty(MediaError, name, { value, enumerable: true }); Object.defineProperty(MediaError.prototype, name, { value, enumerable: true });
    }
    define(globalThis, "MediaError", MediaError);
  }
  if (typeof PerformanceEntry === "function") {
    for (const name of ["PerformancePaintTiming", "PerformanceLongTaskTiming", "PerformanceElementTiming", "LargestContentfulPaint", "LayoutShift", "PerformanceEventTiming", "PerformanceServerTiming", "TaskAttributionTiming"]) {
      defineGlobal(name, class extends PerformanceEntry { constructor() { super(); illegal(); } });
      Object.defineProperty(globalThis[name], "name", { value: name, configurable: true });
    }
  }
  if (typeof FileReader === "undefined" && typeof Blob === "function") {
    const handlers = ["onloadstart", "onprogress", "onload", "onabort", "onerror", "onloadend"];
    class FileReader extends EventTarget {
      constructor() {
        super();
        define(this, "__state", { readyState: 0, result: null, error: null, token: 0 });
        for (const name of handlers) this[name] = null;
      }
      get readyState() { return this.__state.readyState; }
      get result() { return this.__state.result; }
      get error() { return this.__state.error; }
      __fire(type, loaded, total) {
        const event = new ProgressEvent(type, { lengthComputable: true, loaded, total });
        const handler = this["on" + type];
        if (typeof handler === "function") { try { handler.call(this, event); } catch (e) { setTimeout(() => { throw e; }, 0); } }
        this.dispatchEvent(event);
      }
      __read(blob, convert) {
        if (!(blob instanceof Blob)) throw new TypeError("Failed to execute 'read' on 'FileReader': parameter 1 is not of type 'Blob'.");
        const state = this.__state;
        if (state.readyState === 1) throw new DOMException("The object is in an invalid state.", "InvalidStateError");
        const token = ++state.token;
        state.readyState = 1; state.result = null; state.error = null;
        setTimeout(() => {
          if (state.token !== token) return;
          this.__fire("loadstart", 0, blob.size);
          blob.arrayBuffer().then((buffer) => {
            if (state.token !== token) return;
            state.result = convert(new Uint8Array(buffer));
            state.readyState = 2;
            this.__fire("progress", blob.size, blob.size);
            this.__fire("load", blob.size, blob.size);
            this.__fire("loadend", blob.size, blob.size);
          }, (error) => {
            if (state.token !== token) return;
            state.error = error; state.readyState = 2;
            this.__fire("error", 0, blob.size);
            this.__fire("loadend", 0, blob.size);
          });
        }, 0);
      }
      readAsArrayBuffer(blob) { this.__read(blob, (bytes) => bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)); }
      readAsText(blob, encoding) { this.__read(blob, (bytes) => new TextDecoder(encoding || "utf-8").decode(bytes)); }
      readAsBinaryString(blob) { this.__read(blob, (bytes) => { let out = ""; for (let i = 0; i < bytes.length; i++) out += String.fromCharCode(bytes[i]); return out; }); }
      readAsDataURL(blob) {
        this.__read(blob, (bytes) => {
          let binary = "";
          for (let i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
          return "data:" + (blob.type || "application/octet-stream") + ";base64," + btoa(binary);
        });
      }
      abort() {
        const state = this.__state;
        if (state.readyState !== 1) return;
        state.token++; state.readyState = 2; state.result = null;
        this.__fire("abort", 0, 0); this.__fire("loadend", 0, 0);
      }
    }
    for (const [name, value] of Object.entries({ EMPTY: 0, LOADING: 1, DONE: 2 })) {
      Object.defineProperty(FileReader, name, { value, enumerable: true }); Object.defineProperty(FileReader.prototype, name, { value, enumerable: true });
    }
    define(globalThis, "FileReader", FileReader);
  }
  if (typeof DataTransfer === "undefined") {
    class DataTransferItemList extends Array { add() {} remove() {} clear() { this.length = 0; } }
    class DataTransfer {
      constructor() { define(this, "__data", new Map()); define(this, "items", new DataTransferItemList()); define(this, "files", []); this.dropEffect = "none"; this.effectAllowed = "uninitialized"; }
      get types() { return [...this.__data.keys()]; }
      getData(type) { const v = this.__data.get(String(type).toLowerCase()); return v === undefined ? "" : v; }
      setData(type, value) { this.__data.set(String(type).toLowerCase(), String(value)); }
      clearData(type) { if (type === undefined) this.__data.clear(); else this.__data.delete(String(type).toLowerCase()); }
      setDragImage() {}
    }
    define(globalThis, "DataTransfer", DataTransfer);
    define(globalThis, "DataTransferItemList", DataTransferItemList);
  }
  // A window that opens nothing: a pop-up is blocked.
  ensure(globalThis, "open", function open() { return null; });
  ensure(globalThis, "close", function close() {});

  if (typeof HTMLElement === "function") {
  }
  if (typeof HTMLInputElement === "function") ensure(HTMLInputElement.prototype, "showPicker", function showPicker() {});
  if (typeof HTMLDialogElement === "function") {
    ensure(HTMLDialogElement.prototype, "showModal", function showModal() { this.setAttribute("open", ""); });
    ensure(HTMLDialogElement.prototype, "show", function show() { this.setAttribute("open", ""); });
    ensure(HTMLDialogElement.prototype, "close", function close(value) { if (value !== undefined) this.returnValue = String(value); if (this.hasAttribute("open")) { this.removeAttribute("open"); setTimeout(() => this.dispatchEvent(new Event("close")), 0); } });
  }
})();
)JS";

// The on<event> properties of elements and documents (GlobalEventHandlers): the handler is a listener that was added
// when the property was first set, and returning false from it cancels the event.
const char* const kEventHandlerScript = R"JS(
(function () {
  const types = ["abort", "auxclick", "beforeinput", "blur", "cancel", "canplay", "canplaythrough", "change", "click", "close", "contextmenu", "copy", "cut",
    "dblclick", "drag", "dragend", "dragenter", "dragleave", "dragover", "dragstart", "drop", "durationchange", "emptied", "ended", "error", "focus", "formdata",
    "input", "invalid", "keydown", "keypress", "keyup", "load", "loadeddata", "loadedmetadata", "loadstart", "mousedown", "mouseenter", "mouseleave", "mousemove",
    "mouseout", "mouseover", "mouseup", "paste", "pause", "play", "playing", "progress", "ratechange", "reset", "resize", "scroll", "seeked", "seeking", "select",
    "slotchange", "stalled", "submit", "suspend", "timeupdate", "toggle", "volumechange", "waiting", "wheel", "pointerdown", "pointerup", "pointermove",
    "pointerover", "pointerout", "pointerenter", "pointerleave", "pointercancel", "gotpointercapture", "lostpointercapture", "touchstart", "touchend", "touchmove",
    "touchcancel", "transitionend", "animationend", "animationstart", "animationiteration", "readystatechange", "fullscreenchange", "fullscreenerror",
    "selectionchange", "visibilitychange", "securitypolicyviolation", "beforetoggle",
    "animationcancel", "beforematch", "beforexrselect", "command", "contentvisibilityautostatechange", "contextlost", "contextrestored", "cuechange", "installresult", "mousewheel",
    "pointerrawupdate", "scrollend", "scrollsnapchange", "scrollsnapchanging", "selectstart", "transitioncancel", "transitionrun", "transitionstart", "webkitanimationend",
    "webkitanimationiteration", "webkitanimationstart", "webkittransitionend"];
  // (The event a handler of the older name hears is spelled as the older engines spelled it.)
  const eventNames = { webkitanimationend: "webkitAnimationEnd", webkitanimationiteration: "webkitAnimationIteration", webkitanimationstart: "webkitAnimationStart", webkittransitionend: "webkitTransitionEnd",
                       webkitfullscreenchange: "webkitfullscreenchange" };
  // click(): what a click of the mouse does, which is the event, if the element is not disabled.
  Object.defineProperty(HTMLElement.prototype, "click", { value: function click() {
    if (this.hasAttribute("disabled") && /^(button|input|select|textarea|fieldset|optgroup|option)$/.test(this.localName)) return;
    this.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, composed: true, view: globalThis, detail: 1 }));
  }, writable: true, enumerable: true, configurable: true });
  let handlers = new WeakMap();
  __solarSetHelper("eraseElementHandlers", () => { handlers = new WeakMap(); });
  const define = (prototype, type) => {
    Object.defineProperty(prototype, "on" + type, {
      get() { const entry = handlers.get(this || globalThis); return entry && entry[type] ? entry[type].handler : null; },
      set(value) {
        const target = this || globalThis;
        let entry = handlers.get(target);
        if (!entry) { entry = {}; handlers.set(target, entry); }
        let record = entry[type];
        if (!record) {
          record = { handler: null };
          record.listener = (event) => {
            if (!record.handler) return;
            const result = record.handler.call(target, event);
            if (result === false) event.preventDefault();
          };
          entry[type] = record;
          target.addEventListener(eventNames[type] || type, record.listener);
        }
        record.handler = typeof value === "function" || (typeof value === "object" && value !== null && typeof value.call === "function") ? value : null;
      },
      enumerable: true,
      configurable: true,
    });
  };
  const elementPrototypes = [HTMLElement.prototype];
  for (const name of ["SVGElement", "MathMLElement"]) if (typeof globalThis[name] === "function") elementPrototypes.push(globalThis[name].prototype);
  for (const type of types) {
    for (const prototype of elementPrototypes) if (!Object.getOwnPropertyDescriptor(prototype, "on" + type)) define(prototype, type);
    define(Document.prototype, type);
  }
  for (const type of ["beforecopy", "beforecut", "beforepaste", "freeze", "resume", "prerenderingchange", "search", "webkitfullscreenchange", "webkitfullscreenerror"]) define(Document.prototype, type);
  for (const type of ["beforecopy", "beforecut", "beforepaste", "fullscreenchange", "fullscreenerror", "search", "webkitfullscreenchange", "webkitfullscreenerror"]) define(Element.prototype, type);
  for (const type of ["encrypted", "waitingforkey"]) if (typeof HTMLMediaElement === "function") define(HTMLMediaElement.prototype, type);
  // The content attributes, onclick="..." and the like: a function made of the text, set as the property is. On body
  // and frameset the handlers of the window events are the window's.
  const windowTypes = new Set(["load", "error", "message", "hashchange", "popstate", "pageshow", "pagehide", "unload", "beforeunload", "resize", "scroll", "focus", "blur", "storage",
    "afterprint", "beforeprint", "gamepadconnected", "gamepaddisconnected", "languagechange", "messageerror", "offline", "online", "rejectionhandled", "unhandledrejection"]);
  // The window has every handler an element has, and those only it has; body and frameset reflect the window's own.
  const windowOnly = ["appinstalled", "beforeinstallprompt", "devicemotion", "deviceorientation", "deviceorientationabsolute", "pagereveal", "pageswap"];
  for (const type of new Set([...types, ...windowTypes, ...windowOnly, "search"])) if (!("on" + type in globalThis)) define(globalThis, type);
  for (const name of ["HTMLBodyElement", "HTMLFrameSetElement"]) {
    if (typeof globalThis[name] !== "function") continue;
    for (const type of windowTypes) {
      Object.defineProperty(globalThis[name].prototype, "on" + type, { get() { return globalThis["on" + type]; }, set(value) { globalThis["on" + type] = value; }, enumerable: true, configurable: true });
    }
  }
  __solarSetHelper("contentHandler", (element, name, value) => {
    const type = name.slice(2);
    if (!types.includes(type) && !windowTypes.has(type)) return;
    const onWindow = (element instanceof HTMLBodyElement || element instanceof HTMLFrameSetElement) && windowTypes.has(type);
    const target = onWindow ? globalThis : element;
    if (value === null) { target[name] = null; return; }
    let handler;
    try { handler = new Function("event", value); } catch (e) { return; }
    target[name] = handler;
  });
})();
)JS";

}  // namespace

void InstallHtmlApis(Quanta::Embed::Realm& realm) {
  dom::g_refreshControls = &RefreshControls;
  dom::g_validityQuery = &ValidityQuery;
  Install(realm);
}
void InstallHtmlApis(Quanta::Embed::Runtime& runtime) { Install(runtime); }

namespace {

Value IllegalWindowConstructor(Context& ctx, Value, qe::Args, Value) {
  qe::ThrowTypeError(ctx, "Illegal constructor");
  return qe::Undefined();
}

// The elements of the window's document that have `name`, as window[name] is: the element if one has it, or a
// collection of those that do.
bool NamedWindowProperty(qe::Realm* realm, const std::string& name, Value& out) {
  dom::Document* document = DocumentOfRealm(realm);
  if (!document) return false;
  // A child browsing context of that name comes first (window.frames["a"], parent.frames[name]): the window of the iframe, not the iframe.
  if (Object* child = ChildWindowNamed(document, name)) {
    out = qe::FromObject(child);
    return true;
  }
  const std::vector<dom::Element*>* elements = dom::WindowNamedElements(document, name);
  if (!elements || elements->empty()) return false;
  out = elements->size() == 1 ? qe::FromObject(elements->front()) : dom::NewWindowNamedCollection(realm->GetContext(), document, name);
  return true;
}

std::vector<std::string> NamedWindowPropertyNames(qe::Realm* realm) {
  std::vector<std::string> names;
  if (dom::Document* document = DocumentOfRealm(realm)) dom::WindowNamesOf(document, names);
  std::vector<std::string> unique;
  for (const std::string& name : names) {
    if (std::find(unique.begin(), unique.end(), name) == unique.end()) unique.push_back(name);
  }
  return unique;
}

void SetUpWindowInterface(Context& ctx) {
  Value global = qe::FromObject(ctx.get_global_object());
  qe::ClassRef window = qe::DefineClass(ctx, "Window", IllegalWindowConstructor, 0);
  qe::DefineGlobal(ctx, "Window", window.constructor);
  Value eventTarget = qe::Get(ctx, qe::Get(ctx, global, "EventTarget"), "prototype");
  qe::NamedPropertiesHooks hooks;
  hooks.get = NamedWindowProperty;
  hooks.names = NamedWindowPropertyNames;
  Value named = qe::NewNamedPropertiesObject(ctx, global, eventTarget, std::move(hooks));
  qe::SetPrototypeOf(ctx, qe::FromObject(window.prototype), named);
  qe::SetPrototypeOf(ctx, global, qe::FromObject(window.prototype));
}

}  // namespace

// What a window in another origin may reach (CrossOriginProperties of a Window).
qe::CrossOriginHooks WindowCrossOriginHooks() {
  qe::CrossOriginHooks hooks;
  hooks.sameOrigin = [](qe::Realm* caller, qe::Realm* target) {
    if (!caller || !target) return false;
    dom::Document* a = DocumentOfRealm(caller);
    dom::Document* b = DocumentOfRealm(target);
    return a && b && OriginOfDocument(a) == OriginOfDocument(b);
  };
  hooks.properties = {{"window", true, false}, {"self", true, false},   {"location", true, true}, {"close", false, false},
                      {"closed", true, false}, {"focus", false, false}, {"blur", false, false},   {"frames", true, false},
                      {"length", true, false}, {"top", true, false},    {"opener", true, false},  {"parent", true, false},
                      {"postMessage", false, false}};
  hooks.childCount = [](qe::Realm* target) -> uint32_t {
    dom::Document* document = DocumentOfRealm(target);
    return ChildWindowCount(document);
  };
  hooks.childAt = [](qe::Realm* target, uint32_t index) -> std::optional<Value> {
    dom::Document* document = DocumentOfRealm(target);
    if (!document) return std::nullopt;
    Object* window = ChildWindowAt(document, index);
    if (!window) return std::nullopt;
    return qe::FromObject(window);
  };
  hooks.childNamed = [](qe::Realm* target, const std::string& name) -> std::optional<Value> {
    dom::Document* document = DocumentOfRealm(target);
    if (!document) return std::nullopt;
    if (Object* window = ChildWindowNamed(document, name)) return qe::FromObject(window);
    return std::nullopt;
  };
  return hooks;
}

// Scripts that most pages never use are not run until something asks for what they make: the members they would define are accessors until then, and the first one touched
// takes them all away, runs the script (which defines the real ones) and answers with the real member. It makes a window cheaper in memory and in start-up (see InstallWindowOn).
std::map<std::string, std::string>& LazySources() {
  static std::map<std::string, std::string> sources;
  return sources;
}

// __solarMarkLazyStub(fn): see kLazyScript.
Value MarkLazyStub(Context&, Value, qe::Args args, Value) {
  if (args.size() > 0) qe::MarkLazyStub(args[0]);
  return qe::Undefined();
}

// __solarLazySource(id): the text of the script, and the next string the realm compiles is allowed (it is the host's own, whatever the policy of the page says about eval).
Value LazySource(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) return qe::Undefined();
  const auto source = LazySources().find(qe::ToWtf8(ctx, args[0]));
  if (source == LazySources().end()) return qe::Undefined();
  // (SOLAR_LAZY_LOG=1: which of them a page made run.)
  static const bool log = std::getenv("SOLAR_LAZY_LOG") != nullptr;
  if (log) std::fprintf(stderr, "LAZY %s\n", source->first.c_str());
  html::csp::SetTrustedCompile(true);
  return qe::FromWtf8(ctx, source->second);
}
// The Web API files that do nothing in a window without the program's native they start by reading (a window with no GL, no audio device, no camera:
// the test runner's): each returns at its first line there, and was read whole for it, at every window. Not read at all then. Where the native is
// there, the file is run as any other.
struct NeedsNative {
  const char* file;
  const char* native;
};
constexpr NeedsNative kNeedsNative[] = {
    {"webgl.js", "__solarGlCreate"},     {"webaudio.js", "__solarAudio"},       {"media.js", "__solarMediaCanPlay"},
    {"mediastream.js", "__solarCameraOpen"}, {"mediasource.js", "__solarMseCreate"}, {"geolocation.js", "__solarPosition"},
    {"notifications.js", "__solarNotify"}, {"pictureinpicture.js", "__solarPip"},  {"prompts.js", "__solarDialog"},
};
std::vector<bool>& NativesThere() {
  static std::vector<bool> there;
  return there;
}
Value NoteNatives(Context&, Value, qe::Args args, Value) {
  NativesThere().clear();
  for (const Value& v : args) NativesThere().push_back(qe::ToBoolean(v));
  return qe::Undefined();
}

Value LazyDone(Context&, Value, qe::Args, Value) {
  html::csp::SetTrustedCompile(false);
  return qe::Undefined();
}

// __solarLazy(id, [[target, [names], enumerable]...]): see LazySources.
const char* const kLazyScript = R"JS(
(() => {
  const sourceOf = globalThis.__solarLazySource, done = globalThis.__solarLazyDone, mark = globalThis.__solarMarkLazyStub, indirectEval = globalThis.eval;
  const define = Object.defineProperty, describe = Reflect.getOwnPropertyDescriptor, get = Reflect.get, set = Reflect.set;
  delete globalThis.__solarLazySource;
  delete globalThis.__solarLazyDone;
  delete globalThis.__solarMarkLazyStub;
  // specs: [target, names (an array, or one string with a space between them), enumerable, changed, secure]; a name the script changes rather
  // than adds is given back what it was before the script runs, and one it defines only in a secure context is stood in for only there.
  // (The names of the window that wait, and what is to be done once each is there: a script of the program that would read one as the window is made, to finish
  // what it is, asks for that instead, and the file is not run for it.)
  const waiting = new Map();
  // (A file given here as the body of a function, written in the program's own script, is run by calling it: its functions are then of that script, which a page's
  // stack traces and Function.prototype.toString show as the browser's own, as when it runs with the others. Run by eval, they were of the page's script that
  // touched it first, with their source for it to read.)
  const runners = new Map();
  const lazy = (id, specs, around) => {
    const stubs = [], before = [], then = [];
    let loaded = false;
    const ensure = () => {
      if (loaded) return;
      loaded = true;
      for (const [target, name] of stubs) delete target[name];
      for (const [target, name, descriptor] of before) define(target, name, descriptor);
      // (Run as the global code it is, which a nested Evaluate of the host would not be: it would disturb the script that is running. What the program gave it to run with
      // is given back for the time it runs: see kWebApiLazySpec.)
      const runner = runners.get(id);
      runners.delete(id);
      const source = runner ? "" : sourceOf(id);
      if (around) around.before();
      try { if (runner) runner(); else (0, indirectEval)(source); } finally { if (!runner) done(); if (around) around.after(); }
      for (const [target, name] of stubs) if (target === globalThis && waiting.get(name) === then) waiting.delete(name);
      for (const f of then.splice(0)) f();
    };
    const secureContext = globalThis.isSecureContext !== false;
    for (const [target, names, enumerable, changed, secure] of specs) {
      if (secure && !secureContext) continue;
      for (const name of typeof names === "string" ? names.split(" ") : names) {
        if (changed) { const descriptor = describe(target, name); if (descriptor) before.push([target, name, descriptor]); }
        // (The engine marks them, and asks the getter, with itself as its argument, to make the real property when a page asks about the property
        // rather than its value: Object.getOwnPropertyDescriptor sees what would have been there.)
        const getter = function (probe) { ensure(); if (probe !== getter) return get(target, name, this); };
        const setter = function (value) { ensure(); set(target, name, value, this); };
        if (mark) { mark(getter); mark(setter); }
        define(target, name, { get: getter, set: setter, enumerable, configurable: true });
        stubs.push([target, name]);
        if (target === globalThis) waiting.set(name, then);
      }
    }
    return ensure;
  };
  // What a script reads of the window as it starts, as the window has it now (the program's helpers, which are taken off it after, and what a page may put its own in place of:
  // URL, setTimeout): given to it for the time it runs, and what is there then is put back after.
  lazy.around = (names) => {
    const has = (n) => Object.prototype.hasOwnProperty.call(globalThis, n);
    const kept = names.filter(has).map((n) => [n, describe(globalThis, n)]);
    let then = [];
    return {
      before() { then = kept.map(([n]) => [n, describe(globalThis, n)]); for (const [n, d] of kept) define(globalThis, n, d); },
      after() { for (const [n, d] of then) { if (d) define(globalThis, n, d); else delete globalThis[n]; } then = []; },
    };
  };
  lazy.runner = (id, f) => runners.set(id, f);
  lazy.waiting = (name) => waiting.has(name);
  lazy.whenThere = (name, f) => { const then = waiting.get(name); if (then) then.push(f); else f(); };
  define(globalThis, "__solarLazy", { configurable: true, value: lazy });
})();
)JS";

// XMLHttpRequest (src/web/js/xhr-*.js): its three interfaces wait, with the program's helpers it reads as it starts (they are taken off the window as it would have taken
// them, and given back for the time it runs). (A window has ProgressEvent from the UI events: the script defines it only where there is none.)
const char* const kXhrLazySpec = R"JS(
(() => {
  const helpers = ["__solarLoadText", "__solarSyncFetch", "__solarContentTypeOf"];
  const specs = [[globalThis, "XMLHttpRequestEventTarget XMLHttpRequestUpload XMLHttpRequest", false]];
  if (typeof globalThis.ProgressEvent !== "function") specs.push([globalThis, "ProgressEvent", false]);
  globalThis.__solarLazy("xhr", specs, globalThis.__solarLazy.around([...helpers, "__solarMarkTrusted", "URL"]));
  for (const n of helpers) delete globalThis[n];
})();
)JS";

// The streams (src/web/js/streams-*.js: ReadableStream, WritableStream, TransformStream and the rest), likewise: a page that never makes one (most: fetch's
// bodies are read without them) does not run them. They are run by the program, with the helpers they read given back, when the page first touches one of
// their names, or when the program is asked for a stream (a body's, a Blob's): see web::InstallFetchApisStreamsLater.
const char* const kStreamsLazySpec = R"JS(
(() => {
  const helpers = ["__solarBodyState", "__solarBodyTake", "__solarBodyError", "__solarBodyWatch", "__solarBodyFilled", "__solarBodyFailed", "__solarBlobChunk", "__solarRegisterBody"];
  const names = "ReadableStream ReadableStreamDefaultReader ReadableStreamBYOBReader ReadableStreamDefaultController ReadableByteStreamController ReadableStreamBYOBRequest " +
                "WritableStream WritableStreamDefaultWriter WritableStreamDefaultController TransformStream TransformStreamDefaultController TextDecoderStream TextEncoderStream " +
                "CountQueuingStrategy ByteLengthQueuingStrategy";
  const ensure = globalThis.__solarLazy("streams", [[globalThis, names, false]], globalThis.__solarLazy.around(helpers));
  globalThis.__solarSetStreamsLoader(ensure);
  delete globalThis.__solarSetStreamsLoader;
  for (const n of helpers) delete globalThis[n];
})();
)JS";

// The font loading API (src/css/js/fontloading-*.js: FontFace, document.fonts), likewise.
const char* const kFontLoadingLazySpec = R"JS(
(() => {
  const helpers = ["__solarFontOpen", "__solarFontFetch", "__solarFontLocal", "__solarFontDescriptor", "__solarFontShorthand", "__solarFontLoadRule", "__solarFontRuleState",
                   "__solarFontsSetScript", "__solarDocumentFontFaces"];
  globalThis.__solarLazy("fontloading", [[globalThis, "FontFace FontFaceSet FontFaceSetLoadEvent", false], [Document.prototype, ["fonts"], true]],
                         globalThis.__solarLazy.around([...helpers, "__solarFontsPending", "setTimeout"]));
  for (const n of helpers) delete globalThis[n];
})();
)JS";

// The Typed OM (the style values: CSSUnitValue, CSS.px, attributeStyleMap...): nothing in a page uses it unless it is written for it.
const char* const kTypedOmLazySpec = R"JS(
__solarLazy("typedom", [
  [globalThis, "CSSStyleValue CSSKeywordValue CSSNumericArray CSSNumericValue CSSUnitValue CSSMathValue CSSMathSum CSSMathProduct CSSMathMin CSSMathMax CSSMathNegate CSSMathInvert CSSMathClamp CSSTransformComponent CSSTranslate CSSRotate CSSScale CSSSkew CSSSkewX CSSSkewY CSSPerspective CSSMatrixComponent CSSTransformValue CSSColorValue CSSRGB CSSHSL CSSHWB CSSLab CSSLCH CSSOKLab CSSOKLCH CSSColor CSSVariableReferenceValue CSSUnparsedValue CSSImageValue StylePropertyMapReadOnly StylePropertyMap".split(" "), false],
  [Element.prototype, ["attributeStyleMap", "computedStyleMap"], true],
  [CSS, "number percent fr em ex cap ch ic lh rem rex rcap rch ric rlh vw vh vi vb vmin vmax svw svh svi svb svmin svmax lvw lvh lvi lvb lvmin lvmax dvw dvh dvi dvb dvmin dvmax cqw cqh cqi cqb cqmin cqmax cm mm Q in pt pc px deg grad rad turn s ms Hz kHz dpi dpcm dppx x".split(" "), true],
  ...["CSSStyleRule", "CSSKeyframeRule", "CSSPageRule", "CSSNestedDeclarations"].filter((n) => typeof globalThis[n] === "function").map((n) => [globalThis[n].prototype, ["styleMap"], true]),
]);
)JS";

// The Web APIs of src/web-api/js that a page uses only if it is written for them, and that make nothing but what is listed here when they run (no listener, nothing put in
// place of what was there, nothing of the page's read). Each is run when one of its members is first touched. `helpers` are what the program gave the script to run with:
// they are kept until it runs, and those it alone uses are taken off the window at once (they were there until it took them).
struct LazyWebApi {
  const char* file;
  const char* specs;  // the arguments of __solarLazy after the id, as script
  const char* helpers;  // the globals it reads as it starts, separated by spaces
  const char* own;  // of those, the ones nothing else reads
};
const LazyWebApi kLazyWebApis[] = {
  {"xpath.js", R"([[globalThis, ["XPathResult", "XPathExpression", "XPathEvaluator"], false], [Document.prototype, ["createExpression", "createNSResolver", "evaluate"], true]])", "", ""},
  {"urlpattern.js", R"([[globalThis, ["URLPattern"], false]])", "", ""},
  {"webrtc.js", R"([[globalThis, ["RTCPeerConnection", "RTCSessionDescription", "RTCIceCandidate", "RTCPeerConnectionIceEvent", "RTCDataChannel", "webkitRTCPeerConnection"], false]])",
   "__solarMarkTrusted", ""},
  {"indexeddb.js", R"([[globalThis, ["IDBFactory", "IDBRequest", "IDBOpenDBRequest", "IDBDatabase", "IDBTransaction", "IDBObjectStore", "IDBIndex", "IDBKeyRange", "IDBCursor", "IDBCursorWithValue", "IDBVersionChangeEvent"], false], [globalThis, ["indexedDB"], true]])",
   "__solarMarkTrusted __solarIdbRead __solarIdbWrite __solarIdbDelete __solarIdbList", "__solarIdbRead __solarIdbWrite __solarIdbDelete __solarIdbList"},
  {"observable.js", R"([[globalThis, ["Observable", "Subscriber"], false], [EventTarget.prototype, ["when"], false]])", "", ""},
  {"websocketstream.js", R"([[globalThis, ["WebSocketError", "WebSocketStream"], false]])", "", ""},
  {"locks.js", R"([[globalThis, ["LockManager", "Lock"], false], [Navigator.prototype, ["locks"], true]])", "", ""},
  {"compression.js", R"([[globalThis, ["CompressionStream", "DecompressionStream"], false]])", "__solarZNew __solarZWrite __solarZFinish __solarZFree", "__solarZNew __solarZWrite __solarZFinish __solarZFree"},
};

// SOLAR_LAZY_AUDIT=1 (for working out which Web API files can wait to be asked for): each file is run as a script of its own, and what it added, changed or took away on the
// window, on each interface and its prototype, and on the window's objects, and which of the program's helpers it called as it ran, is written to stderr, one line of JSON a file.
const char* const kLazyAuditBefore = R"JS((() => {
  const roots = () => {
    const out = [["globalThis", globalThis]], seen = new Set([globalThis]);
    for (const n of Object.getOwnPropertyNames(globalThis)) {
      const d = Object.getOwnPropertyDescriptor(globalThis, n);
      if (!d || !("value" in d) || d.value === null || (typeof d.value !== "function" && typeof d.value !== "object")) continue;
      if (!seen.has(d.value)) { seen.add(d.value); out.push([n, d.value]); }
      if (typeof d.value === "function" && d.value.prototype && typeof d.value.prototype === "object" && !seen.has(d.value.prototype)) { seen.add(d.value.prototype); out.push([n + ".prototype", d.value.prototype]); }
    }
    for (const n of ["navigator", "document", "screen", "performance", "location", "history", "visualViewport", "localStorage", "sessionStorage", "crypto", "customElements", "styleMedia", "clientInformation"]) {
      try { const v = globalThis[n]; if (v && typeof v === "object" && v === globalThis[n] && !seen.has(v)) { seen.add(v); out.push(["@" + n, v]); } } catch {}
    }
    return out;
  };
  const snap = () => {
    const m = new Map();
    for (const [path, obj] of roots()) {
      const o = new Map();
      for (const k of Reflect.ownKeys(obj)) { const d = Reflect.getOwnPropertyDescriptor(obj, k); o.set(k, d ? [d.value, d.get, d.set, d.enumerable] : null); }
      m.set(obj, [path, o]);
    }
    return m;
  };
  const calls = [];
  let active = false, before = null;
  for (const n of Object.getOwnPropertyNames(globalThis)) {
    if (!n.startsWith("__solar") || typeof globalThis[n] !== "function") continue;
    const f = globalThis[n];
    const d = Object.getOwnPropertyDescriptor(globalThis, n);
    Object.defineProperty(globalThis, n, { ...d, value: function(...a) { if (active) calls.push(n + (n === "__solarSetHelper" ? ":" + a[0] : "")); return new.target ? Reflect.construct(f, a, new.target) : Reflect.apply(f, this, a); } });
  }
  Object.defineProperty(globalThis, "__solarAudit", { configurable: true, value: {
    start() { before = snap(); calls.length = 0; active = true; },
    end(file, error) {
      active = false;
      const after = snap(), added = [], changed = [], removed = [];
      const key = (k) => typeof k === "symbol" ? "@@" + String(k) : k;
      for (const [obj, [path, keys]] of before) {
        const now = after.get(obj);
        if (!now) continue;
        for (const [k, d] of now[1]) {
          if (!keys.has(k)) added.push([path, key(k), d ? d[3] : false]);
          else { const o = keys.get(k); if (!o || !d || !Object.is(o[0], d[0]) || o[1] !== d[1] || o[2] !== d[2]) changed.push([path, key(k), d ? d[3] : false]); }
        }
        for (const k of keys.keys()) if (!now[1].has(k)) removed.push([path, key(k)]);
      }
      __solarAuditPrint(JSON.stringify({ file, error, added, changed, removed, calls: [...new Set(calls)] }));
    },
  } });
})();)JS";

Value LazyAuditPrint(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() > 0) std::fprintf(stderr, "LAZYAUDIT %s\n", qe::ToWtf8(ctx, args[0]).c_str());
  return qe::Undefined();
}

// And the files that tools/lazy-web-apis.py found to wait as well (see there). They are registered where they would have run, among the others.
const LazyWebApi kGeneratedLazyWebApis[] = {
#include "LazyWebApis.inc"
};
// And the files that wait only where the program's native is there (the browser's own window): what they define there was seen by the audit with its natives stood in for
// (SOLAR_LAZY_AUDIT=1 SOLAR_AUDIT_FAKE_NATIVES=1, then tools/lazy-web-apis.py). The window ran them whole for every page and every frame, a page that plays no sound
// and makes no MediaSource included: 60 KB of script and the objects of some thirty interfaces. SOLAR_EAGER_NATIVE_WEB_APIS=1 runs them as before.
const LazyWebApi kNativeLazyWebApis[] = {
  {"mediasource.js", R"([[globalThis, "MediaSource SourceBuffer SourceBufferList __solarMediaSourceOf", false, false], [URL, "createObjectURL revokeObjectURL", true, true]])", "__solarMarkTrusted __solarMediaCanPlay __solarMediaSourceOf __solarMse __solarMseAddBuffer __solarMseAppend __solarMseBuffer __solarMseCreate __solarMseSource", "__solarMediaCanPlay __solarMseAddBuffer __solarMseAppend __solarMseBuffer __solarMseCreate __solarMseSource"},
  {"webaudio.js", R"([[globalThis, "AudioContext OfflineAudioContext BaseAudioContext AudioBuffer AudioParam AudioNode AudioDestinationNode GainNode AudioScheduledSourceNode OscillatorNode ConstantSourceNode AudioBufferSourceNode StereoPannerNode BiquadFilterNode DelayNode DynamicsCompressorNode ChannelSplitterNode ChannelMergerNode AnalyserNode ScriptProcessorNode AudioProcessingEvent PannerNode WaveShaperNode ConvolverNode AudioListener MediaElementAudioSourceNode MediaStreamAudioSourceNode webkitAudioContext webkitOfflineAudioContext", false, false]])", "__solarAudio __solarAudioDecode __solarMarkTrusted", "__solarAudio __solarAudioDecode"},
};
const char* const kLazyAtScript = R"JS(Object.defineProperty(globalThis, "__solarLazyAt", { configurable: true, value: (id, specs, helpers, own) => {
  const has = (n) => Object.prototype.hasOwnProperty.call(globalThis, n);
  const kept = helpers ? helpers.split(" ").filter(has).map((n) => [n, Object.getOwnPropertyDescriptor(globalThis, n)]) : [];
  let put = [];
  globalThis.__solarLazy(id, specs, kept.length ? {
    before() { put = kept.filter(([n]) => !has(n)); for (const [n, d] of put) Object.defineProperty(globalThis, n, d); },
    after() { for (const [n] of put) delete globalThis[n]; },
  } : null);
  if (own) for (const n of own.split(" ")) delete globalThis[n];
} });
)JS";

// Registers them (before the program's helpers are taken off the window: what they need is kept for them).
std::string WebApiLazySpec() {
  std::string out = "(() => {\n  const lazy = globalThis.__solarLazy;\n  const keep = (names) => names.filter((n) => Object.prototype.hasOwnProperty.call(globalThis, n)).map((n) => [n, Object.getOwnPropertyDescriptor(globalThis, n)]);\n";
  out += "  const around = (kept) => { let put = []; return { before() { put = kept.filter(([n]) => !Object.prototype.hasOwnProperty.call(globalThis, n)); for (const [n, d] of put) Object.defineProperty(globalThis, n, d); }, after() { for (const [n] of put) delete globalThis[n]; } }; };\n";
  for (const LazyWebApi& api : kLazyWebApis) {
    out += "  { const kept = keep(\"" + std::string(api.helpers) + "\".split(\" \").filter(Boolean)); lazy(\"webapi:" + api.file + "\", " + api.specs + ", around(kept)); for (const n of \"" + api.own + "\".split(\" \").filter(Boolean)) delete globalThis[n]; }\n";
  }
  return out + "})();\n";
}

// The browser's own scripts are the same text in every window: they are parsed once more for the thread, and each window after runs what was parsed, with functions of its own (a page with five
// frames parsed the megabyte and a half of them six times, which was most of the time and memory of a frame). The text is held once, and given to the environment that keeps what it compiled.
template <typename Host>
qe::EvaluateResult EvaluateBuiltin(Host& host, std::string_view source, const std::string& filename) {
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    static const bool off = std::getenv("SOLAR_NO_BUILTIN_CACHE") != nullptr;
    FrameEnvironment* environment = CurrentFrameEnvironment();
    // (Only from the second window on: a page that never has a frame or a next page would keep the parse of them for nothing, a few megabytes.)
    static std::unordered_map<std::string, int> runs;
    if (environment && !off && ++runs[filename] > 1) {
      static std::unordered_map<std::string, std::shared_ptr<const std::string>> texts;
      std::shared_ptr<const std::string>& text = texts[filename];
      if (!text || *text != source) text = std::make_shared<const std::string>(source);
      if (std::shared_ptr<qe::Script> script = environment->CompileScript(filename, text)) return host.EvaluateScript(*script);
    }
  }
  return host.Evaluate(source, filename);
}

// (What the other layers run of their own scripts, the events and the streams, goes the same way.)
const bool g_builtinEvaluatorSet = [] {
  web::g_builtinEvaluator = [](qe::Realm& realm, std::string_view source, const std::string& filename) { return EvaluateBuiltin(realm, source, filename); };
  return true;
}();

template <typename Host>
void InstallWindowOn(Host& host, dom::Document* document, Quanta::Embed::Realm* realm, Object* reuseProxy) {
  // (The program's own scripts run once as the window is made: what the optimizing JIT made of their loops and functions was compiled for nothing, and took as long as
  // they did. SOLAR_OPT_SETUP=1 lets it.)
  static const bool optSetup = std::getenv("SOLAR_OPT_SETUP") != nullptr;
  std::optional<Quanta::Embed::OptimizerHold> holdOptimizer;
  if (!optSetup) holdOptimizer.emplace();
  // The parts of the browser that are written in script are not in a page's stack traces: a page sees its own functions, as in any browser. (Its own scripts
  // go by their addresses, so none of these names is one of them.)
  static const bool hidden = [] {
    for (const char* name : {"animations.js", "events.js", "fontloading.js", "forms.js", "handlers.js", "layout.js", "lazy.js", "link", "page", "platform.js", "reflect.js", "resize", "streams.js",
                             "stubs.js", "typedom-geometry.js", "typedom-lazy.js", "typedom.js", "web-api.js", "web-api-lazy.js", "window.js", "worker-scope.js", "xhr.js",
                             // (and the pieces the bindings of the lower layers run in each realm, which are kept compiled as these are)
                             "custom-elements.js", "node-constants.js", "dom-constants.js", "fetch-iterators.js", "encoding.js", "url-iterators.js", "css-namespace.js",
                             "css-iterators.js", "css-functions.js", "css-adopted-sheets.js", "css-escape.js", "xhr-lazy.js", "fontloading-lazy.js", "web-api-natives.js", "web-api-end.js",
                             "web-api-helpers.js", "hide-globals.js", "streams-lazy.js"}) {
      qe::HideFromStackTraces(name);
    }
    return true;
  }();
  (void)hidden;
  Context& ctx = host.GetContext();
  if (document) {
    dom::SetAssociatedDocument(ctx, document);
    document->globalObject = ctx.get_global_object();
    document->realm = realm;
    if (realm) RegisterRealmDocument(realm, document);
    document->NoteWrite();
  }
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    // The window script is run through a WindowProxy, which stays the same across navigations of an iframe.
    Value proxy;
    if (reuseProxy && qe::IsWindowProxy(Value(reuseProxy)) && qe::SetWindowProxyTarget(Value(reuseProxy), *realm)) {
      proxy = Value(reuseProxy);
    } else {
      proxy = qe::NewWindowProxy(*realm, WindowCrossOriginHooks());
    }
    if (document && qe::IsObject(proxy)) {
      document->globalObject = proxy.as_object();
      document->NoteWrite();
    }
  }
  // The window is a Window, which has a named properties object in its prototype chain, between Window.prototype and
  // EventTarget.prototype, for window[name].
  SetUpWindowInterface(ctx);
  // The proxy took the prototype of the global when it was made, before it was a Window: it follows it now, for
  // window instanceof Window and Object.prototype.toString.call(window).
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    if (document && qe::IsObject(qe::FromObject(document->globalObject))) qe::SetWindowProxyTarget(qe::FromObject(document->globalObject), host);
  }
  {
    // (The navigator says what the requests say: one User-Agent.)
    std::string script = kWindowScript;
    const auto put = [&](const std::string& token, const std::string& value) {
      for (size_t at; (at = script.find(token)) != std::string::npos;) script.replace(at, token.size(), value);
    };
    std::string agent = net::DefaultUserAgent();
    if (document) {
      if (const std::optional<url::Url> at = url::Parse(document->url); at && at->host) agent = net::UserAgentFor(*at->host);
    }
    put("__SOLAR_USER_AGENT__", agent);
    put("__SOLAR_APP_VERSION__", agent.rfind("Mozilla/", 0) == 0 ? agent.substr(8) : agent);
    put("__SOLAR_PLATFORM__", net::NavigatorPlatform());
    EvaluateBuiltin(host, script, "window.js");
  }
  EvaluateBuiltin(host, kEventHandlerScript, "handlers.js");
  qe::DefineAccessor(qe::Get(ctx, qe::Get(ctx, qe::FromObject(ctx.get_global_object()), "Document"), "prototype").as_object(), "referrer", DocumentReferrer, nullptr);
  { const auto platform = EvaluateBuiltin(host, kPlatformScript, "platform.js"); if (!platform.ok) std::fprintf(stderr, "platform.js: %s\n", platform.error.c_str()); }
  // SOLAR_PRELUDE=file runs a script of the developer's before anything of the page's, for looking into what a site does.
  if (const char* prelude = std::getenv("SOLAR_PRELUDE")) {
    std::ifstream in(prelude, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    host.Evaluate(text, "prelude.js");
  }
  { const auto stubs = EvaluateBuiltin(host, kStubScript, "stubs.js"); if (!stubs.ok) std::fprintf(stderr, "stubs.js: %s\n", stubs.error.c_str()); }
  { const auto reflect = EvaluateBuiltin(host, ReflectScript(), "reflect.js"); if (!reflect.ok) std::fprintf(stderr, "reflect.js: %s\n", reflect.error.c_str()); }
  { const auto forms = EvaluateBuiltin(host, FormScript(), "forms.js"); if (!forms.ok) std::fprintf(stderr, "forms.js: %s\n", forms.error.c_str()); }
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    // (What runs the scripts that wait: see kLazyScript. Here, before the first of them.)
    qe::DefineGlobalFunction(ctx, "__solarLazySource", LazySource, 1);
    qe::DefineGlobalFunction(ctx, "__solarLazyDone", LazyDone, 0);
    qe::DefineGlobalFunction(ctx, "__solarMarkLazyStub", MarkLazyStub, 1);
    EvaluateBuiltin(host, kLazyScript, "lazy.js");
  }
  // The streams, where web::InstallFetchApisStreamsLater left them to wait (the helpers they read are on the window, and they are not): run as a function of the
  // program's own script (see kLazyScript's runners) the first time they are asked for.
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    Context& c = host.GetContext();
    const Value global = qe::FromObject(c.get_global_object());
    if (qe::IsCallable(qe::Get(c, global, "__solarRegisterBody")) && !qe::HasProperty(c, global, "ReadableStream")) {
      std::string script = "globalThis.__solarLazy.runner(\"streams\", function () {\n";
      script += web::StreamsSource();
      script += "\n});\n";
      script += kStreamsLazySpec;
      const auto streamsResult = EvaluateBuiltin(host, script, "streams-lazy.js");
      if (!streamsResult.ok) std::fprintf(stderr, "streams-lazy.js: %s\n", streamsResult.error.c_str());
    }
  }
  // XMLHttpRequest, which a page of today seldom uses (it has fetch): run when the page first touches one of what it defines (it was two milliseconds of every
  // window, and what it compiled was kept by each).
  {
    std::string xhr;
    for (const char* const* piece = web::kScriptXhr; *piece; ++piece) xhr += *piece;
    static const bool eagerXhr = std::getenv("SOLAR_EAGER_XHR") != nullptr;
    bool waits = false;
    if constexpr (std::is_same_v<Host, qe::Realm>) {
      if (!eagerXhr) {
        if (std::string& kept = LazySources()["xhr"]; kept.empty()) kept = xhr;
        EvaluateBuiltin(host, kXhrLazySpec, "xhr-lazy.js");
        waits = true;
      }
    }
    if (!waits) {
      const auto xhrResult = EvaluateBuiltin(host, xhr, "xhr.js");
      if (!xhrResult.ok) std::fprintf(stderr, "xhr.js: %s\n", xhrResult.error.c_str());
    }
  }
  // The Typed OM is written in script, over the CSS interfaces. The first piece is the geometry (DOMRect, DOMMatrix...), which getBoundingClientRect gives and so is made at once; the rest is
  // made when the page first touches it (a realm of a Runtime has no way to do that, and has it at once).
  {
    std::string geometry;
    for (const char* const* piece = web::kScriptTypedOmGeometry; *piece; ++piece) geometry += *piece;
    const auto geometryResult = EvaluateBuiltin(host, geometry, "typedom-geometry.js");
    if (!geometryResult.ok) std::fprintf(stderr, "typedom-geometry.js: %s\n", geometryResult.error.c_str());
    std::string typedOm;
    for (const char* const* piece = web::kScriptTypedOm; *piece; ++piece) typedOm += *piece;
    typedOm += "\n__solarTypedOm.install(); delete globalThis.__solarTypedOm;\n";
    if constexpr (std::is_same_v<Host, qe::Realm>) {
      LazySources()["typedom"] = std::move(typedOm);
      const auto lazyResult = EvaluateBuiltin(host, kTypedOmLazySpec, "typedom-lazy.js");
      if (!lazyResult.ok) std::fprintf(stderr, "typedom-lazy.js: %s\n", lazyResult.error.c_str());
    } else {
      const auto typedOmResult = EvaluateBuiltin(host, typedOm, "typedom.js");
      if (!typedOmResult.ok) std::fprintf(stderr, "typedom.js: %s\n", typedOmResult.error.c_str());
    }
  }
  // The geometry of elements.
  layout::InstallLayoutNatives(ctx);
  std::string geometry;
  for (const char* const* piece = web::kScriptLayout; *piece; ++piece) geometry += *piece;
  const auto geometryResult = EvaluateBuiltin(host, geometry, "layout.js");
  if (!geometryResult.ok) std::fprintf(stderr, "layout.js: %s\n", geometryResult.error.c_str());
  // And the font loading API, which waits as XMLHttpRequest does.
  {
    std::string fontLoading;
    for (const char* const* piece = web::kScriptFontLoading; *piece; ++piece) fontLoading += *piece;
    static const bool eager = std::getenv("SOLAR_EAGER_FONT_LOADING") != nullptr;
    bool waits = false;
    if constexpr (std::is_same_v<Host, qe::Realm>) {
      if (!eager) {
        if (std::string& kept = LazySources()["fontloading"]; kept.empty()) kept = fontLoading;
        EvaluateBuiltin(host, kFontLoadingLazySpec, "fontloading-lazy.js");
        waits = true;
      }
    }
    if (!waits) {
      const auto fontLoadingResult = EvaluateBuiltin(host, fontLoading, "fontloading.js");
      if (!fontLoadingResult.ok) std::fprintf(stderr, "fontloading.js: %s\n", fontLoadingResult.error.c_str());
    }
  }
  // And Web Animations.
  std::string animations;
  for (const char* const* piece = web::kScriptAnimations; *piece; ++piece) animations += *piece;
  const auto animationsResult = EvaluateBuiltin(host, animations, "animations.js");
  if (!animationsResult.ok) std::fprintf(stderr, "animations.js: %s\n", animationsResult.error.c_str());
  // And the Web APIs of src/web-api that are written in script (in a window, those most pages never use when they are first asked for: see kLazyWebApis).
  qe::DefineGlobalFunction(ctx, "__solarSetHelper", SetHelper, 2);  // (for these too: forms.js took it away)
  static const bool eagerWebApis = std::getenv("SOLAR_EAGER_WEB_APIS") != nullptr;
  if constexpr (std::is_same_v<Host, qe::Realm>) {
    if (!eagerWebApis) {
      // (Made again for each window, not kept: it is three quarters of a megabyte.)
      std::string eager;
      eager.reserve(800000);
      eager += kLazyAtScript;
      static const bool audit = std::getenv("SOLAR_LAZY_AUDIT") != nullptr;
      static const bool readAll = std::getenv("SOLAR_READ_ALL_WEB_APIS") != nullptr;
      NativesThere().assign(std::size(kNeedsNative), true);
      if (!audit && !readAll) {
        qe::DefineGlobalFunction(ctx, "__solarNoteNatives", NoteNatives, 0);
        std::string ask = "__solarNoteNatives(";
        for (const NeedsNative& needs : kNeedsNative) ask += std::string(&needs == kNeedsNative ? "" : ", ") + "typeof globalThis." + needs.native + " === \"function\"";
        ask += "); delete globalThis.__solarNoteNatives;";
        EvaluateBuiltin(host, ask, "web-api-natives.js");
      }
      const auto nativeMissing = [&](std::string_view file) {
        for (size_t i = 0; i < std::size(kNeedsNative); ++i) {
          if (file == kNeedsNative[i].file) return i < NativesThere().size() && !NativesThere()[i];
        }
        return false;
      };
      webapi::ScriptFiles([&](std::string_view file, std::string_view source) {
        if (nativeMissing(file)) {
          // (What it takes away of the program's helpers as it starts is taken away still: those it reads after its native are not there.)
          static constexpr std::string_view kDelete = "delete globalThis.";
          for (size_t at = source.find(kDelete); at != std::string_view::npos; at = source.find(kDelete, at + 1)) {
            size_t end = at + kDelete.size();
            while (end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_' || source[end] == '$')) ++end;
            const std::string_view name = source.substr(at + kDelete.size(), end - at - kDelete.size());
            if (name.starts_with("__solar")) eager += "delete globalThis." + std::string(name) + ";\n";
          }
          return;
        }
        const bool lazy = std::any_of(std::begin(kLazyWebApis), std::end(kLazyWebApis), [&](const LazyWebApi& api) { return file == api.file; });
        const LazyWebApi* generated = std::find_if(std::begin(kGeneratedLazyWebApis), std::end(kGeneratedLazyWebApis), [&](const LazyWebApi& api) { return file == api.file; });
        if (generated == std::end(kGeneratedLazyWebApis)) generated = nullptr;
        static const bool eagerNative = std::getenv("SOLAR_EAGER_NATIVE_WEB_APIS") != nullptr;
        bool native = false;
        if (!generated && !eagerNative) {
          const LazyWebApi* found = std::find_if(std::begin(kNativeLazyWebApis), std::end(kNativeLazyWebApis), [&](const LazyWebApi& api) { return file == api.file; });
          if (found != std::end(kNativeLazyWebApis)) {
            generated = found;
            native = true;
          }
        }
        if (!lazy && generated && !audit) {
          if (native) {
            // (A file of its own IIFE: run by a function of web-api.js when it is asked for. See kLazyScript.)
            eager += "globalThis.__solarLazy.runner(\"webapi:" + std::string(file) + "\", function () {\n";
            eager += source;
            eager += "\n});\n";
          } else if (std::string& kept = LazySources()["webapi:" + std::string(file)]; kept.empty()) {
            kept = source;
          }
          eager += "__solarLazyAt(\"webapi:" + std::string(file) + "\", " + generated->specs + ", \"" + generated->helpers + "\", \"" + generated->own + "\");\n";
        } else if (!lazy) {
          eager += source;
          eager += '\n';
        } else if (std::string& kept = LazySources()["webapi:" + std::string(file)]; kept.empty()) {
          kept = source;
        }
      });
      if (audit) {
        qe::DefineGlobalFunction(ctx, "__solarAuditPrint", LazyAuditPrint, 1);
        // (SOLAR_AUDIT_FAKE_NATIVES=1: the natives of the browser's own window (src/gui), which the test runner has not, are stood in for by functions that answer
        // with themselves, so that the files that start by reading them are seen to define what they define there.)
        if (std::getenv("SOLAR_AUDIT_FAKE_NATIVES")) {
          std::string names;
          for (const NeedsNative& needs : kNeedsNative) {
            webapi::ScriptFiles([&](std::string_view file, std::string_view source) {
              if (file != needs.file) return;
              for (size_t at = source.find("__solar"); at != std::string_view::npos; at = source.find("__solar", at + 1)) {
                size_t end = at + 7;
                while (end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_')) ++end;
                if (end > at + 7) names += "\"" + std::string(source.substr(at, end - at)) + "\",";
              }
            });
          }
          for (const char* dynamic : {"__solarGlOps", "__solarGlCreate", "__solarGlInfo", "__solarGlResize", "__solarGlDestroy", "__solarGl", "__solarGlPresent", "__solarMseCreate", "__solarMseAddBuffer",
                                      "__solarMseAppend", "__solarMseBuffer", "__solarMseSource"})
            names += "\"" + std::string(dynamic) + "\",";
          host.Evaluate("(() => { const stub = new Proxy(function () {}, { get: (t, k) => k === Symbol.toPrimitive ? () => 0 : k === 'then' ? undefined : stub, apply: () => stub, construct: () => stub });"
                        " for (const n of [" + names + "]) if (!Object.prototype.hasOwnProperty.call(globalThis, n) && !['__solarMarkTrusted', '__solarPermissions', '__solarMediaSourceOf'].includes(n)) Object.defineProperty(globalThis, n, { value: stub, configurable: true, writable: true }); })();",
                        "audit-natives.js");
        }
        host.Evaluate(kLazyAuditBefore, "audit.js");
        webapi::ScriptFiles([&](std::string_view file, std::string_view source) {
          if (std::any_of(std::begin(kLazyWebApis), std::end(kLazyWebApis), [&](const LazyWebApi& api) { return file == api.file; })) return;
          host.Evaluate("__solarAudit.start()", "audit.js");
          const auto r = host.Evaluate(source, "web-api.js");
          std::string error = r.ok ? "" : r.error;
          std::string quoted;
          for (char c : error) { if (c == '"' || c == '\\') quoted += '\\'; if (c != '\n') quoted += c; }
          host.Evaluate("__solarAudit.end(\"" + std::string(file) + "\", \"" + quoted + "\")", "audit.js");
        });
        eager.clear();
      }
      const auto webApiResult = EvaluateBuiltin(host, eager, "web-api.js");
      if (!webApiResult.ok) std::fprintf(stderr, "web-api.js: %s\n", webApiResult.error.c_str());
      const auto lazyResult = EvaluateBuiltin(host, WebApiLazySpec(), "web-api-lazy.js");
      if (!lazyResult.ok) std::fprintf(stderr, "web-api-lazy.js: %s\n", lazyResult.error.c_str());
    }
  }
  if (!std::is_same_v<Host, qe::Realm> || eagerWebApis) {
    const auto webApiResult = EvaluateBuiltin(host, webapi::Script(), "web-api.js");
    if (!webApiResult.ok) std::fprintf(stderr, "web-api.js: %s\n", webApiResult.error.c_str());
  }
  EvaluateBuiltin(host, "delete globalThis.__solarLazy; delete globalThis.__solarLazyAt;", "web-api-end.js");
  EvaluateBuiltin(host, "delete globalThis.__solarMarkTrusted; delete globalThis.__solarSetHelper; globalThis.__solarTakePaintTools?.(); delete globalThis.__solarTakePaintTools;", "web-api-helpers.js");  // (each of the program's scripts has taken it by now)
  EvaluateBuiltin(host, kHideEngineGlobalsScript, "hide-globals.js");
}

const char* const kHideEngineGlobalsScript = R"JS((() => {
  const names = ["gc", "forceGC", "testWithTypedArrayConstructors", "buildString", "setImmediate", "clearImmediate", "global", "ShadowRealm", "TypedArray", "GeneratorFunction",
                 "AsyncGeneratorFunction", "AsyncGeneratorPrototype", "AsyncIteratorPrototype"];
  for (const name of names.concat(Object.getOwnPropertyNames(globalThis).filter((n) => n.startsWith("@@")))) delete globalThis[name];
})();)JS";

void InstallWindow(Quanta::Embed::Runtime& runtime, dom::Document* document) { InstallWindowOn(runtime, document, nullptr, nullptr); }
void InstallWindow(Quanta::Embed::Realm& realm, dom::Document* document, Quanta::Object* reuseProxy) {
  InstallWindowOn(realm, document, &realm, reuseProxy);
}

}  // namespace solar::html
