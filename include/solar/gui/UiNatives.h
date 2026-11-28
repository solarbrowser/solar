/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <string>

#include "quanta/Embed.h"
#include "solar/net/Ipc.h"

namespace solar::gui {

// The one native of the browser's interface page (and of no other page): __solarUiSend(text), which asks the browser for something (a command: its verb, and what it is for after a tab).
// The browser tells the page its state by calling globalThis.__solarUiState(state).
void InstallUiNatives(Quanta::Embed::Realm& realm, net::ipc::Channel& link);

// Asks the browser to open an address in a new tab (from the program: a link followed); `activate` to show it.
void OpenWindow(net::ipc::Channel& link, const std::string& address, bool activate);
// What a page asks of the user, through the browser (src/web-api/js/prompts.js takes them): __solarDialog(kind, message, value), which waits and gives what was answered (null for
// no); __solarPermission(name), what has been decided; __solarPermissionRequest(name, callback), which asks and calls back; __solarPosition(callback), where the computer is (callback(text, ok)).
void InstallDialogNatives(Quanta::Embed::Realm& realm, net::ipc::Channel& link);
// A DialogReply as it came (any thread). True where something was waiting for it; otherwise it is the page thread's, for DeliverPermissionReply.
bool DeliverDialogReply(const std::string& bytes);
void DeliverPermissionReply(const std::string& bytes);
// The same for what was picked for __solarPickFiles(accept, multiple, callback) (a Picked message; the page's thread): callback(files), or null where nothing was.
void DeliverPicked(const std::string& bytes);
// What takes the files dropped on the page (Picked with the id 0), on the page's thread: where, and what makes the array of File in a context.
void SetDropHandler(std::function<void(int x, int y, const std::function<Quanta::Value(Quanta::Context&)>& files)> handler);
// A WindowEvent as it came (the page's thread): given to the listener of the realm that opened the window, or the page's own.
void DeliverWindowEvent(const std::string& bytes);
// A picture of a camera (a Camera message; any thread).
void DeliverCamera(const std::string& bytes);
// Sound of a microphone (a Microphone message; any thread).
void DeliverMicrophone(const std::string& bytes);
// What became of a notification (a Notification message; the page's thread).
void DeliverNotification(const std::string& bytes);
// What the print panel asks for (a Print message), and taking it. The page's thread.
void DeliverPrint(const std::string& bytes);
// What was done in the picture-in-picture window (a PipEvent message; the page's thread).
void DeliverPip(const std::string& bytes);
// The video under a point of the page's window that picture-in-picture can take, for the program's button over it: its box as it shows, in the window's CSS pixels
// (left, top, width, height). And the button was pressed: that video goes to the small window.
bool PipVideoAt(Quanta::Embed::Realm& realm, double x, double y, double box[4]);
void PipPressed(Quanta::Embed::Realm& realm);
bool TakePrint(std::string& options, bool& preview);
// The page is going: what waits is told no (any thread), and the callbacks of a realm are let go of (the page's thread).
void EndDialogs();
void ForgetDialogRealm(Quanta::Embed::Realm* realm);

}  // namespace solar::gui
