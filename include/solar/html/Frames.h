/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "quanta/Embed.h"
#include "solar/dom/Node.h"

// Pages and their frames: running a document in a realm, and the nested browsing contexts that iframe elements make,
// each of which is a realm and a document of its own.
namespace solar::html {

// What the program around the pages gives them: realms to make frames in, and the text of what a page or frame asks
// for. One is set for the thread, and is there for as long as any page is.
class FrameEnvironment {
 public:
  virtual ~FrameEnvironment() = default;
  // A document's history moved without another document: pushState, replaceState, a fragment (what: 0 a new entry, 1 the current one changed), back or forward among its own
  // entries (2, by `delta`), or script asked to go beyond them (3, by `delta`). `state` is the entry's history.state as structured-clone bytes.
  virtual void HistoryChanged(dom::Document* /*document*/, int /*what*/, int /*delta*/, const std::string& /*url*/, const std::string& /*state*/) {}
  // location.reload() of the page at the top.
  virtual void Reload(dom::Document* /*document*/, const std::string& /*url*/) {}
  // The state the entry of a document had, where it is loaded again.
  virtual std::string HistoryState(dom::Document* /*document*/) { return std::string(); }

  // A realm that has every API a window has, but is not yet one: the Frame sets it up. The environment owns it, and
  // keeps it for as long as the page that made it.
  virtual Quanta::Embed::Realm* CreateRealm() = 0;

  // The text of the resource at an absolute URL, or nothing if there is none to be had.
  virtual std::optional<std::string> Load(const std::string& url) = 0;
  // The same for a script or a style sheet, which a page asks for with no CORS: a response from another origin that Opaque Response
  // Blocking blocks comes back with no text.
  // The same for the document of a frame that is navigated, which a service worker of its scope is asked for first.
  // The address of the document a realm is for, when it is known (a frame's): what the realm's requests resolve against and take as their origin.
  // A navigation a script asked a frame for (location, a form): the request, from the document at `referrer` which has `referrerPolicy` for its requests.
  struct NavigationRequest {
    std::string url, method = "GET", body, contentType, referrer, referrerPolicy, destination = "iframe";
  };
  virtual std::optional<std::string> LoadNavigationRequest(const NavigationRequest& request) { return LoadNavigation(request.url); }
  // Where a navigation that LoadNavigation answered ended up after its redirects (the address itself when there were none).
  virtual std::string NavigatedUrl(const std::string& url) { return url; }
  virtual void SetRealmUrl(Quanta::Embed::Realm*, const std::string& /*url*/) {}
  virtual std::optional<std::string> LoadNavigation(const std::string& url) { return Load(url); }
  virtual std::optional<std::string> LoadNoCors(const std::string& url, bool /*styleSheet*/) { return Load(url); }
  // The same for a module script and for a font, which are asked for with CORS (the server has to allow the page's origin).
  virtual std::optional<std::string> LoadModule(const std::string& url) { return Load(url); }
  // The same for a script and a module, as the text the environment keeps (what was fetched stays for the next page): the compiled script holds it too, and neither is a copy.
  virtual std::shared_ptr<const std::string> LoadNoCorsShared(const std::string& url, bool styleSheet) {
    std::optional<std::string> text = LoadNoCors(url, styleSheet);
    return text ? std::make_shared<const std::string>(std::move(*text)) : nullptr;
  }
  virtual std::shared_ptr<const std::string> LoadModuleShared(const std::string& url) {
    std::optional<std::string> text = LoadModule(url);
    return text ? std::make_shared<const std::string>(std::move(*text)) : nullptr;
  }
  // The same, without waiting: `done` is called with the text (or nothing, when it could not be got) when it is here, which may be at once.
  virtual void LoadModuleSharedAsync(const std::string& url, std::function<void(std::shared_ptr<const std::string>)> done) { done(LoadModuleShared(url)); }
  virtual std::optional<std::string> LoadFont(const std::string& url) { return Load(url); }
  // css::FontPendingProbe's: an environment that waits for every font says no.
  virtual bool FontPending(const std::string&, std::function<void()>) { return false; }

  // What the resource at the URL is, as the Content-Type header would say: text/html, or an XML type.
  virtual std::string ContentType(const std::string& url) {
    const std::string path = url.substr(0, url.find_first_of("?#"));
    if (path.ends_with(".xhtml") || path.ends_with(".xht")) return "application/xhtml+xml";
    if (path.ends_with(".svg")) return "image/svg+xml";
    if (path.ends_with(".xml")) return "application/xml";
    return "text/html";
  }

  // Whether the script at this URL is one the page is to go without (the test harness, which is already in place).
  virtual bool SkipScript(const std::string&) { return false; }

  // The script at `address` is wanted (one a page's script made): it starts to come now, and `ready` is called once it is here (at once if it is). False where the environment cannot say
  // when (the script is then loaded where it is run, and the page waits for it there).
  virtual bool WhenScriptReady(const std::string&, std::function<void()>) { return false; }

  // <link rel=preload> and modulepreload: `done` says whether it could be had, once it is here. `as` is what it is for ("module" for modulepreload).
  virtual void PreloadResource(const std::string& url, const std::string& /*as*/, std::function<void(bool)> done) { done(Load(url).has_value()); }

  // The resource at `url` will be asked for soon (the modules a module imports): start getting it, without waiting.
  virtual void Prefetch(const std::string&) {}

  // The script at `address` compiled, if the environment keeps compiled scripts (one parse for every realm that runs it).
  // Null: the page compiles it itself.
  virtual std::shared_ptr<Quanta::Embed::Script> CompileScript(const std::string&, const std::string&) { return nullptr; }
  virtual std::shared_ptr<Quanta::Embed::Script> CompileScript(const std::string& address, std::shared_ptr<const std::string> code) { return CompileScript(address, *code); }

  // Runs the jobs script has queued: the microtask checkpoint, after a script has run.
  virtual void RunJobs() = 0;

  // Told of a script that threw, with what it said.
  virtual void ScriptFailed(const std::string&) {}

  // The page of `document` goes to another address (a script set location, or a form was submitted). Only the top document of a window asks;
  // `method` is GET or POST, and a POST has its body and type. The program does it when what asked has returned.
  virtual void Navigate(dom::Document*, const std::string& /*url*/, bool /*replace*/, const std::string& /*method*/, const std::string& /*body*/, const std::string& /*contentType*/) {}
  // Said just before Navigate: the Referer the navigation carries (empty: none), by the page's address and its policy.
  virtual void NavigationReferrer(dom::Document*, const std::string& /*referrer*/) {}
};

void SetFrameEnvironment(FrameEnvironment* environment);
// The one that is set, or null.
FrameEnvironment* CurrentFrameEnvironment();
// What the page's script asks for with location and forms: it goes to the environment.
// The referrer policy of the link or form that is about to navigate (its rel=noreferrer, its referrerpolicy), for the navigation that follows; it is used once.
void SetNextNavigationPolicy(const std::string& policy);
// The Referer a navigation from `document` to `target` carries: the document's policy (meta referrer), or the one of `element` (a link's rel=noreferrer or referrerpolicy). Empty: none.
std::string ReferrerForNavigation(const dom::Document* document, const dom::Element* element, const std::string& target);
void RequestNavigation(dom::Document* document, const std::string& url, bool replace, const std::string& method = "GET", const std::string& body = "", const std::string& contentType = "");
// How long scripts have run (for looking at where the time of a page goes).
double ScriptMillis();
// The window's load event waits for what the markup has asked for (a picture): DelayDocumentLoad is false when the document has loaded already.
bool DelayDocumentLoad(dom::Document* document);
void ResumeDocumentLoad(dom::Document* document);

// Host code that makes or touches the things of a realm has to run as that realm, or the prototypes and holders it
// finds are those of the realm that happens to be running. RunInRealm runs `work` that way.
void RunInRealm(Quanta::Embed::Realm& realm, const std::function<void()>& work);

// What the user does to a page (Interaction.cpp). Each runs script, so it is run in the realm of the document. DispatchPointer fires a
// mouse event at `target` (a press also moves the focus); DispatchClick fires a click and does what the target does for it (toggles,
// submits, follows a label). Both say whether no script stopped the event. TypeInto types `text` into a text control, or edits it
// (kind: "text", "backspace", "delete", "left", "right", "home", "end"); it says whether the control was one that took it.
// Where the pointer is in the window's own viewport (not the frame's): what screenX, screenY and the movement of the mouse events that follow come from.
void SetPointerScreenPosition(double x, double y);
bool DispatchPointer(dom::Document* document, dom::Element* target, const char* type, double x, double y, int button, int buttons);
// With the pointer locked (the Pointer Lock API) the mouse events go to the locked element, with how far the pointer moved.
bool DispatchLocked(dom::Document* document, const char* type, double x, double y, int button, int buttons, double movementX, double movementY);
bool DispatchClick(dom::Document* document, dom::Element* target, double x, double y, int button);
// A key (type: keydown, keypress, keyup; modifiers: 1 ctrl, 2 shift, 4 alt, 8 meta) goes to `target`; false when a script cancelled it.
bool DispatchKey(dom::Document* document, dom::Element* target, const char* type, const std::string& key, const std::string& code, int keyCode, bool repeat, int modifiers);
// The pointer went from one element to another (either may be null): mouseout/leave and mouseover/enter.
void DispatchHover(dom::Document* document, dom::Element* from, dom::Element* to, double x, double y);
bool TypeInto(dom::Document* document, dom::Element* target, const std::string& text, const char* kind);
// The option at `index` of a select chosen by the user (mode 0 alone, 1 toggled, 2 extending the last choice); true if the selection changed (input and change fired).
bool ChooseOption(dom::Document* document, dom::Element* select, size_t index, int mode);
// The first row a list shows (a select with a size or several).
void SetListTop(dom::Document* document, dom::Element* select, size_t top);
// The focus moves to the next thing the keyboard reaches (the one before, going backwards); false when there is none.
bool FocusNext(dom::Document* document, bool backwards);
// A range input dragged to `fraction` of its length (the release is `final`), and the arrow keys on a range or a number input.
bool SetRange(dom::Document* document, dom::Element* target, double fraction, bool final);
bool StepControl(dom::Document* document, dom::Element* target, int direction);
// The arrow keys on a radio button.
bool MoveInRadioGroup(dom::Document* document, dom::Element* target, int direction);
// Back or forward along the entries a page's script made with history.pushState; false when there is none that way (the window goes along its pages instead).
bool HistoryStep(dom::Document* document, int delta);
// The selection of the text of the page: from one point (a text node and units into its data) to another, a whole element's contents, none; and what it holds.
void SelectText(dom::Document* document, dom::Node* anchor, uint32_t anchorOffset, dom::Node* focus, uint32_t focusOffset);
void SelectContents(dom::Document* document, dom::Element* element);
void ClearSelection(dom::Document* document);
std::string SelectedText(dom::Document* document);
// One call of a drag and drop in one document (JsForms.cpp "drag": phase "start", "tick", "over", "leave", "drop", "end", "fileover", "filedrop"), with `target` under
// the pointer; `extra` is what the phase is given (what is carried, the effect, the array of File). What it answers, "" for nothing.
std::string DispatchDrag(dom::Document* document, const char* phase, dom::Element* target, double x, double y, const Quanta::Value* extra = nullptr);
std::string DispatchDrag(dom::Document* document, const char* phase, dom::Element* target, double x, double y, const std::string& extra);
// The copy, cut or paste event of the keyboard, at `target` (the body where null), with what is being pasted: nothing where no script stopped it, and otherwise what the
// script put on the clipboard.
std::optional<std::string> DispatchClipboard(dom::Document* document, dom::Element* target, const char* type, const std::string& text);
// A turn of the wheel over `target`; false if a script cancelled it.
bool DispatchWheel(dom::Document* document, dom::Element* target, double x, double y, double dx, double dy);
void FireChange(dom::Document* document, dom::Element* target);
// Tells the environment (FrameEnvironment::HistoryChanged).
void NoteHistoryChanged(dom::Document* document, int what, int delta, const std::string& url, const std::string& state);
std::string LoadedHistoryState(dom::Document* document);
void RequestReload(dom::Document* document);
// The document among the frames of `top` (itself too, for 0) whose historyMover is `mover`; null where it is gone.
dom::Document* DocumentOfMover(dom::Document* top, uint32_t mover);
// An element's scroll position moved (by the user or by script): its scroll event is fired at the next frame of its document.
void NoteElementScrolled(dom::Element* element);
// The caret (or the selection, when the two differ) of a text control, in UTF-16 units of its value.
void SetCaret(dom::Document* document, dom::Element* target, size_t start, size_t end);

// What a form control shows (its value, whether it is checked, what it says when it is a button or a list), and where the caret and the
// selection of a text control are. False for an element that is not a control.
struct ControlView {
  std::string kind, type, value, placeholder, label;
  bool checked = false, indeterminate = false, disabled = false, readOnly = false;
  size_t start = 0, end = 0;  // in UTF-16 units of the value
  struct Option {
    std::string label;
    bool selected = false, disabled = false, group = false, indented = false;
  };
  std::vector<Option> options;  // a select's
  size_t rows = 1, top = 0;
  bool multiple = false;
  double fraction = 0;  // a range's thumb, 0 to 1
};
bool ReadControl(dom::Element* element, ControlView& out);
// Asks the script of the window for the state of the controls that changed since, and keeps it for ReadControl (which gives it as it was committed).
// Called before a frame is made.
void RefreshControls(dom::Document* document);
// The same for the pages of the frames the document holds (and theirs): what their controls show is asked of their own scripts.
void RefreshFrameControls(dom::Document* document);
// Whether the document has an iframe (kept while its tree is as it was).
// The iframe's initial about:blank document and window, made now where they were left to be made when first asked for.
void EnsureFrameDocument(dom::Element* iframe);
bool HasIframes(dom::Document* document);
// Whether the element is :valid (0), :invalid (1), :in-range (2) or :out-of-range (3).
bool ValidityQuery(const dom::Element* element, int which);

// Parses `markup` into `document`, a document made in `realm` that has had InstallWindow, runs its scripts, and
// fires DOMContentLoaded and, once the frames in it have loaded, load. Returns whether every script ran.
bool LoadPage(Quanta::Embed::Realm& realm, dom::Document* document, std::string_view markup, std::string_view contentType = "text/html");
// The same for a page of HTML in UTF-8 whose markup comes in pieces from the network: it is parsed as it comes, and `next` (asked for the next piece, which it may wait for) gives false
// when the piece it gave is the last. What the page needs is asked for as the parser meets it (and by the preload scanner before that), not once all of it is here.
bool LoadPageStreaming(Quanta::Embed::Realm& realm, dom::Document* document, std::function<bool(std::string&)> next);

// The address that relative ones in a document are resolved against, and the loader's answer for an address (a blob:
// URL's bytes included).
std::string DocumentBaseUrl(const dom::Document* document);
// The address that says whose a document is (its origin and its cookies): its own, or for an about: document in a frame the one of the document that made it, and
// "about:blank" (no one's) in a frame sandboxed without allow-same-origin. A base element has no say, nor has anything script can redefine.
std::string CreatorUrl(const dom::Document* document);
std::optional<std::string> LoadResource(const std::string& url);
// The same for a module script (asked for with CORS).
std::optional<std::string> LoadModuleResource(const std::string& url);
std::shared_ptr<const std::string> LoadModuleSharedResource(const std::string& url);
// The same without waiting for it (see Environment::LoadModuleSharedAsync).
void LoadModuleSharedResourceAsync(const std::string& url, std::function<void(std::shared_ptr<const std::string>)> done);
// Starts getting a resource that is wanted later, without waiting for it.
void PrefetchResource(const std::string& url);
// Whether what is being loaded is a style sheet (the page is not to be drawn while it is waited for).
bool LoadingStyleSheet();
// What a data: URL holds.
std::optional<std::string> DecodeDataUrlText(const std::string& address);

// For the cross-origin view of a window: a document's origin, and the windows of its frames, by index or by name.
std::string OriginOfDocument(const dom::Document* document);
std::vector<Quanta::Object*> ChildWindowsOf(dom::Document* document);
// How many child windows there are, counting the frames whose initial about:blank window is not made yet, and the one at an index (made, if it was not).
uint32_t ChildWindowCount(dom::Document* document);
Quanta::Object* ChildWindowAt(dom::Document* document, uint32_t index);
Quanta::Object* ChildWindowNamed(dom::Document* document, const std::string& name);

// Makes the tree hooks that give iframe elements their contexts. Called by the HTML bindings.
void InstallFrameHooks();

}  // namespace solar::html
