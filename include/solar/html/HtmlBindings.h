/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "quanta/Embed.h"

namespace solar::dom {
struct Document;
struct Node;
}

namespace solar::html {

// Gives a realm what the HTML parser and serializer add to the DOM: Element.innerHTML and outerHTML,
// insertAdjacentHTML and DOMParser. Call it after dom::InstallNodeApis.
void InstallHtmlApis(Quanta::Embed::Realm& realm);
// The script that takes from a global object what the engine puts there for its own use and for testing it (Node's `global` and `setImmediate`, `gc`, the names of its intrinsics): a browser's
// window has none of them, and a page that lists its window or asks for them knows by them what it is running on. Run after the program's own scripts, which are done with them.
extern const char* const kHideEngineGlobalsScript;
void InstallHtmlApis(Quanta::Embed::Runtime& runtime);

// Defines HTMLElement's subinterfaces (HTMLDivElement and the rest) and tells the DOM which element gets which.
void DefineHtmlElementInterfaces(Quanta::Context& ctx);
// HTMLElement.dataset.
void DefineDataset(Quanta::Context& ctx);

// Makes the realm a page's: window and its names, document (the given one, or the document the realm has),
// and the window's own EventTarget methods and on<event> handlers. Call it once, after InstallHtmlApis.
void InstallWindow(Quanta::Embed::Runtime& runtime, dom::Document* document = nullptr);
// `reuseProxy`, the WindowProxy of the window an iframe had before a navigation, is made to front this window instead.
void InstallWindow(Quanta::Embed::Realm& realm, dom::Document* document = nullptr, Quanta::Object* reuseProxy = nullptr);

// What the frames of a window are made of: the natives its script reads them with, and the members of iframe elements.
void DefineFrameNatives(Quanta::Context& ctx);
void DefineIframeMembers(Quanta::Context& ctx, Quanta::Object* prototype);
void DefineScriptMembers(Quanta::Context& ctx, Quanta::Object* prototype);
void DefineStyleMembers(Quanta::Context& ctx, Quanta::Object* prototype);
void DefineLinkMembers(Quanta::Context& ctx, Quanta::Object* prototype);
// focus(), blur(), tabIndex and activeElement; and what the tree does when the focused node leaves it.
void DefineFocusMembers(Quanta::Context& ctx);
// document.open(), write(), writeln() and close().
void DefineDocumentWriting(Quanta::Context& ctx);
void FocusAfterRemove(dom::Node* node);

}  // namespace solar::html
