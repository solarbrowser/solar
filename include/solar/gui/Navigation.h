/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "solar/gui/Wire.h"
#include "solar/net/HttpClient.h"
#include "solar/net/Ipc.h"
#include "solar/net/Loop.h"

namespace solar::gui {

// The page's way to a document: it asks the browser, which fetches it (the cookies, the redirects, the cache and files are the browser's) and says what comes, which the handler is told of
// from the loop of the page. The same as a fetch of the network client for what a navigation is told of: the status, the type of the document, where it came from, the body, the end.
class RemoteNavigation {
 public:
  RemoteNavigation(net::Loop& pageLoop, net::ipc::Channel& link) : loop_(pageLoop), link_(link) {}

  // Asks for the document at `url` (the method and the body of `options` go with it; `kind` and `entry` say what it is for the history). `handler` is to be there until it ends. Called on the page's
  // thread. The number the browser knows the navigation by.
  uint32_t Fetch(const url::Url& url, net::FetchHandler& handler, const net::FetchOptions& options, wire::Navigate::Kind kind = wire::Navigate::Kind::New, int entry = -1);
  // The page is on `address` now, having come there by the navigation with that number (0: one the page did itself).
  void Committed(const std::string& address, uint32_t navigation);
  // A step back or forward along the history of the window, which the browser keeps.
  void HistoryGo(int delta);
  // The page moved in its history without another document (see wire::ToBrowser::SameDocument).
  void SameDocument(uint8_t what, int delta, const std::string& address, const std::string& state, uint32_t mover);
  // The history.state that came with the head of that navigation, taken once.
  std::string TakeState(uint32_t navigation) {
    const auto found = states_.find(navigation);
    if (found == states_.end()) return std::string();
    std::string state = std::move(found->second);
    states_.erase(found);
    return state;
  }
  // The browser asks the page to go to an entry its document made: steps of (whose, by how much).
  using Steps = std::vector<std::pair<uint32_t, int>>;
  void SetTraverse(std::function<void(Steps)> traverse) { traverse_ = std::move(traverse); }
  // The browser asks the page to go to an address (as a step along the history for an entry, or as a new navigation for -1), on the page's thread.
  void SetGoTo(std::function<void(std::string, int)> goTo) { goTo_ = std::move(goTo); }
  // The interface page's: the state of the browser, as a JSON text, on the page's thread.
  void SetUiHandler(std::function<void(std::string)> handler) { ui_ = std::move(handler); }
  // The browser asks the page to find words in it (the bytes of a Find message), on the page's thread.
  void SetFindHandler(std::function<void(std::string)> handler) { find_ = std::move(handler); }
  // A permission the page asked for was answered (the bytes of a DialogReply), on the page's thread.
  void SetPermissionHandler(std::function<void(std::string)> handler) { permission_ = std::move(handler); }
  // Pieces of what the user picked (the bytes of a Picked message), on the page's thread.
  void SetPickedHandler(std::function<void(std::string)> handler) { picked_ = std::move(handler); }
  // News of a window the page opened, or was opened by (the bytes of a WindowEvent), on the page's thread.
  void SetWindowHandler(std::function<void(std::string)> handler) { windows_ = std::move(handler); }
  // News of a notification the page showed (the bytes of a Notification), the same way.
  // Another page's change to localStorage or sessionStorage (the bytes of a StorageChanged), the same way.
  void SetStorageHandler(std::function<void(std::string)> handler) { storage_ = std::move(handler); }
  // The browser asks for the page to be printed, the same way.
  // What was done in the picture-in-picture window, the same way.
  void SetPipHandler(std::function<void(std::string)> handler) { pip_ = std::move(handler); }
  void SetPrintHandler(std::function<void(std::string)> handler) { print_ = std::move(handler); }
  void SetNotificationHandler(std::function<void(std::string)> handler) { notifications_ = std::move(handler); }
  // What a navigation that went to another process ends with (the page stays where it is).
  static constexpr const char* kTransferred = "navigation moved to another process";
  // What the browser said (from any thread: it is put on the loop of the page).
  void Deliver(wire::ToRenderer type, std::string bytes);

 private:
  void Handle(wire::ToRenderer type, const std::string& bytes);

  net::Loop& loop_;
  net::ipc::Channel& link_;
  std::function<void(std::string, int)> goTo_;
  std::function<void(Steps)> traverse_;
  std::map<uint32_t, std::string> states_;
  std::function<void(std::string)> ui_;
  std::function<void(std::string)> find_;
  std::function<void(std::string)> permission_;
  std::function<void(std::string)> picked_;
  std::function<void(std::string)> windows_;
  std::function<void(std::string)> notifications_;
  std::function<void(std::string)> storage_;
  std::function<void(std::string)> print_;
  std::function<void(std::string)> pip_;
  uint32_t next_ = 1;
  std::map<uint32_t, net::FetchHandler*> pending_;  // (the page's thread)
};

}  // namespace solar::gui
