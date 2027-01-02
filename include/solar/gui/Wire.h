/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <string>

#include "solar/net/Ipc.h"

// What the window (the browser process: it has the screen, the keyboard and the pointer) and the page (the renderer process: it is not trusted) say to each other. The window sends what
// the user does and how large the window is; the page sends the pictures it has drawn (in memory both can see: the window only reads it), and what it asks of the window (a title, the
// clipboard, full screen, the pointer held). Every message is checked when it is read.
namespace solar::gui::wire {

enum class ToRenderer : uint8_t {
  Resize = 1, Input, BufferReleased, Shutdown,
  // The answer to a navigation (every one has the id the page gave it): the head of the response, its body in pieces, the end, or an error in their place; and a restart, where the
  // browser asks again from the start before any of the body went (what was heard is dropped, and the head comes again).
  NavHead = 8, NavBody, NavEnd, NavError, NavRestart,
  // The navigation (U32 id) went to another process (the page's site is not the address's): this page stays as it is. And: the browser asks the page to go to an address as a step along
  // the history (String url, I32 entry), which is what back and forward come to when the entry is of the page's own site.
  NavTransferred = 13, GoTo = 14,
  // How much sound the window has been given and not played, of a stream (U32 id, U64 frames): the page keeps time by it.
  AudioQueued = 16,
  // What the window's own page (the browser's interface, a renderer of its own) is told: the state of the browser (a JSON text), when it changes.
  UiState = 18,
  // Find in the page (String words, U8 what: 0 find them from the start, 1 the next, 2 the one before, 3 stop): the page selects the match and scrolls to it, and says how many there are (FindResult).
  Find = 20,
  // The answer to a storage request (U32 id, bool ok, then the bytes that were asked for).
  StorageReply = 24,
  // Whether the content blocker hides what the lists' cosmetic rules name (U8: 1 on, 0 off): sent when a page's process starts and when the setting changes.
  Blocking = 36,
  // The answer to a Dialog (U32 id, bool ok, String text): what was typed for a prompt, "granted", "denied" or "prompt" for a permission.
  DialogReply = 38,
  // The files the user picked for a Dialog of the kind PickFiles, in pieces (U32 id, U8 PickedPart, then what the part has). Only these: the page's process reads no files.
  Picked = 40,
  WindowEvent = 42,
  // A picture of a camera the page opened (U32 stream, I32 width, I32 height, then B, G, R, A in memory).
  Camera = 44,
  // Sound of a microphone the page opened (U32 stream, String mono 32-bit floats, 48000 a second).
  Microphone = 45,
  // What became of a notification the page showed (U32 number, String "show", "click", "close" or "error").
  Notification = 46,
  // Another page changed localStorage or sessionStorage (U8 1 for the session's, String origin, String the change).
  StorageChanged = 47,
  // The print panel asks for the page on paper (String options, as gui::PrintOptions reads them; U8 1 for the pictures of a preview, 0 for the file).
  Print = 48,
  // What was done in the picture-in-picture window (String "close", "back", "toggle", "mute", "seek" or "resize", U32 width -- for seek, thousandths of the whole -- U32 height).
  PipEvent = 49,
  // Back or forward to an entry the document the page has made (U32 n, then n steps of U32 whose and I32 by how much): the script goes there, nothing is loaded. "Whose" is
  // 0 for the page's own document, else the number a frame's document was given when it first made an entry (dom::Document::historyMover).
  Traverse = 50,
  // Whether the page's tab is the one the window shows (U8: 1 shown, 0 not). A page starts as shown; one that is not for a while gives back what it can make again (see Compositor).
  Visibility = 51,
};
enum class ToBrowser : uint8_t {
  NewBuffer = 32, Frame, Title, Clipboard, Fullscreen, PointerLock, Quit,
  // The page asks the browser to take a frame's document from an address (the browser does the fetching, and lets the page ask for the origin of what comes); it says what it has
  // committed to (the origins it asks for are then the one it is on).
  Navigate = 40, NavCommitted,
  // A step back or forward along the history of the window, which the page has no entries of (I32 delta); the browser keeps them.
  HistoryGo = 42,
  // The sound of the page's media, played by the window: a stream is opened (U32 id, I32 rate, I32 channels), given samples (U32 id, then 32-bit floats, a frame after a frame), paused (U32 id,
  // bool), cleared (U32 id) and closed (U32 id).
  AudioOpen = 48, AudioData, AudioPause, AudioClear, AudioClose,
  // What the page stores is kept by the browser (the page's process has no disk): a StorageRequest, answered by StorageReply.
  Storage = 56,
  // What the interface page asks of the browser (a text: a verb, and a tab and what it is for); only the interface's process is heard on it.
  UiCommand = 64,
  // The address of the icon the page has (a text): the browser fetches it, as the page is not to be trusted with what the interface shows.
  Favicon = 65,
  // How many matches the page has for the words it was asked to find, and which is the one that is selected (U32 count, U32 index from 1; 0 for none).
  FindResult = 66,
  // The page asks something of the user (U32 id, U8 DialogKind, String text: the message, or the permission's name; String value: what a prompt starts with). The browser shows
  // it in its interface, under the address it knows the page to be on, and answers with DialogReply.
  Dialog = 67,
  // An address is to be opened in a new tab: a link or a form of target=_blank, window.open (String address, String method, String body, String body type, U8 1 to show it).
  OpenWindow = 68,
  // What a page does to a window it opened, or to the one that opened it (U32 tab, 0 for its own; U8 WindowOp; String a, String b): a message (its data, the origin it is
  // for), closing, an address to go to. The browser knows which tabs opened which and does nothing for others.
  WindowOp = 69,
  // The page is done with a camera or a microphone (U32 stream).
  CameraClose = 70,
  // A notification (U32 number, U8 0 to show it, 1 to close it; String title, String body, String tag): shown only for an origin that was allowed "notifications".
  Notify = 71,
  // Whether the page holds a screen wake lock (U8).
  WakeLock = 72,
  // The answer to Print (U8 preview, String title, U32 pages in all, U32 pages chosen; then U32 n and n Strings, PNG pictures, or the String PDF). A file is kept only where
  // the user pressed save in the panel.
  Printed = 73,
  // window.print(): the browser may show its print panel.
  PrintWanted = 74,
  // The picture-in-picture window (U8 0 open: U32 width, U32 height of the video; 1 a picture: I32 width, I32 height, String B, G, R, A; 2 close; 3 how the video is:
  // U8 paused, U8 muted, U64 position and U64 duration in milliseconds).
  Pip = 75,
  // The page asked for DRM (a decryption module) and plays nothing: the interface says Solar has no license for one.
  Drm = 76,
  // A file the page gives the user (a link with a download attribute): U8 1 for the last piece of it, String name, String piece.
  SaveDownload = 77,
  // The page moved in its history without another document (U8 0 a new entry, 1 the current one changed, 2 it went back or forward; I32 by how much; String the address it is on;
  // String the entry's state, structured-clone bytes; U32 whose document did it, as in ToRenderer::Traverse).
  SameDocument = 78,
};
enum class WindowOp : uint8_t { Message = 0, Close = 1, Navigate = 2 };
// What the browser tells a page about the other window (U8 0 a message, 1 closed; U32 tab; String the sender's origin; String the data; String the origin it is for).
constexpr uint8_t kWindowMessage = 0, kWindowClosed = 1;

// (PermissionState asks what has been decided and shows nothing. Position is not shown either: it is where the computer is, answered only to an origin that was allowed
// "geolocation", as "latitude longitude accuracy", or false with "code message".)
// (PickFiles: String text is what is accepted, as the input's `accept` says it; String value is "multiple" where more than one may be.)
// (ClipboardRead is answered only to an origin that was allowed "clipboard-read", with what the clipboard holds.)
// (OpenOpener: window.open with a window to talk to, String text the address or empty, String value the origin of the frame that asks; the answer is the new tab's number.
// Opener: the number of the tab that opened this one, or 0.)
// (OpenCamera, String text the device or empty: answered only to an origin that was allowed "camera", with the stream's number, or false with a DOMException's name.
// OpenMicrophone is as OpenCamera, for "microphone". Devices: a line "kind\tid\tlabel" for each camera ("videoinput") and microphone ("audioinput"); the labels of a kind only to an origin allowed it.)
enum class DialogKind : uint8_t { Alert = 0, Confirm, Prompt, Permission, PermissionState, Position, PickFiles, ClipboardRead, OpenOpener, Opener, OpenCamera, Devices, OpenMicrophone };
constexpr size_t kMaxClipboard = size_t{4} << 20;
// A file begins (String name, String type, U64 when it was changed, in milliseconds); more of its bytes (String); all there is (bool: false where nothing was picked).
enum class PickedPart : uint8_t { File = 0, Bytes = 1, End = 2 };
constexpr size_t kPickedPiece = size_t{4} << 20;
// The most that is taken for one pick.
constexpr uint64_t kMaxPicked = uint64_t{512} << 20;
constexpr size_t kMaxDialogText = size_t{1} << 14;

// A document to take: the browser is trusted to fetch it, the page is not trusted to say what it is, so the address is checked there.
struct Navigate {
  uint32_t id = 0;
  // What the navigation is for the history: a new entry, the page again, a step to an entry the browser named (GoTo), or another page in the place of the current entry.
  enum class Kind : uint8_t { New, Reload, Traversal, Replace } kind = Kind::New;
  int32_t entry = -1;
  std::string url;
  std::string method = "GET";  // GET or POST
  std::string body, bodyType;
  std::string referrer;  // the address a page that asked for this navigation gives as its referrer, as the page's policy lets it (empty: none)
};
void Write(net::ipc::Writer& out, const Navigate& navigate);
// False where it is not one (a method that is none, a body too large).
bool Read(net::ipc::Reader& in, Navigate& navigate);

struct NavHead {
  uint32_t id = 0;
  int32_t status = 0;
  std::string contentType, finalUrl;
  // history.state of the entry that is gone to or loaded again (structured-clone bytes; empty where it has none).
  std::string state;
};
void Write(net::ipc::Writer& out, const NavHead& head);
bool Read(net::ipc::Reader& in, NavHead& head);

// A file of what the page stores (IndexedDB, the Cache API, a service worker's registrations), asked of the browser: the origin it is of is the page's (the browser checks it is one the page
// was let have), the id is of the file and not a path. For a list the answer is the ids, a line each.
struct StorageRequest {
  // (CookieGet and CookieSet are the network's cookies, asked the same way: `origin` the document's, `data` its URL and, after a newline, the line to set; maxBytes 1 where
  // the document is of the same site as the page at the top.)
  // (WebLoad and WebChange are localStorage and sessionStorage: `maxBytes` 1 for the session's, `data` the change, as webapi::WebStorageChange encodes it.)
  enum class Op : uint8_t { Read, Write, Remove, List, CookieGet, CookieSet, WebLoad, WebChange } op = Op::Read;
  uint32_t id = 0;
  uint8_t area = 0;  // StorageArea
  std::string origin, file;
  uint32_t maxBytes = 0;  // for a read: the first so many bytes (0: all)
  uint64_t offset = 0;    // for a read of maxBytes: from where (0: the start)
  std::string data;       // for a write
};
void Write(net::ipc::Writer& out, const StorageRequest& request);
bool Read(net::ipc::Reader& in, StorageRequest& request);

// The most a navigation's body may be, as the page sends it (a form).
constexpr size_t kMaxNavigationBody = size_t{32} << 20;
// The most a file of storage may be in a message.
constexpr size_t kMaxStorageFile = size_t{60} << 20;

// How large the window is: in points, in pixels, and the pixels a point comes to.
struct Geometry {
  int32_t width = 0, height = 0, pixelWidth = 0, pixelHeight = 0;
  float density = 1;
  bool dark = false;  // the colours the user wants (prefers-color-scheme of the pages)
  bool reducedMotion = false;  // (prefers-reduced-motion)
};
void Write(net::ipc::Writer& out, const Geometry& geometry);
// False where it is not a window (sizes below 1 or above what a screen has).
bool Read(net::ipc::Reader& in, Geometry& geometry);

// What the user did, as the page needs to know it (keys are SDL's key codes; modifiers are SDL's mod bits).
struct Input {
  // (PointerUnlock: the window took the pointer back from the page that had it locked: the focus went, or another page came to the front. FileOver: files dragged in from
  // outside are over the page at x, y; FileLeave: they are not any more. What is dropped comes as Picked, with the id 0.)
  enum class Kind : uint8_t { KeyDown, KeyUp, Text, Motion, ButtonDown, ButtonUp, Wheel, PointerUnlock, FileOver, FileLeave } kind = Kind::Motion;
  uint32_t key = 0;
  uint16_t mod = 0;
  bool repeat = false;
  uint8_t button = 0;
  float x = 0, y = 0, xrel = 0, yrel = 0;  // the pointer, and for a wheel the steps (x, y) and the place (xrel, yrel)
  std::string text;       // a text input
  std::string clipboard;  // what the clipboard held when a key that pastes was pressed
};
void Write(net::ipc::Writer& out, const Input& input);
bool Read(net::ipc::Reader& in, Input& input);

// A picture of the page: the memory (sent along as a descriptor with the message) is `stride` * `height` bytes of 32-bit pixels (B, G, R, A in memory), and is the `index`th of the ones in use.
struct NewBuffer {
  uint32_t index = 0;
  int32_t width = 0, height = 0, stride = 0;
};
void Write(net::ipc::Writer& out, const NewBuffer& buffer);
bool Read(net::ipc::Reader& in, NewBuffer& buffer);

// The page has drawn into the buffer: it is not touched until the window says it is let go of.
struct Frame {
  uint32_t index = 0;
  uint64_t serial = 0;
};
void Write(net::ipc::Writer& out, const Frame& frame);
bool Read(net::ipc::Reader& in, Frame& frame);

// Largest sizes a buffer or a window may have (a renderer is not asked for more memory than a screen has).
constexpr int32_t kMaxPixels = 16384;

}  // namespace solar::gui::wire
