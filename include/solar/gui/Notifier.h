/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <string>

// The system's notifications: org.freedesktop.Notifications on Linux, toasts on Windows (src/gui/Notifier.cpp), the notification center on macOS (src/gui/NotifierMac.mm).
namespace solar::gui {

// What became of a notification, by the caller's key: "show", "click", "close" or "error". `activation` goes with a click where the system gives one (an xdg-activation token,
// which lets the window come to the front). Called on a thread of the notifier's; null to hear no more.
using NotificationListener = std::function<void(uint64_t key, const std::string& what, const std::string& activation)>;
void SetNotificationListener(NotificationListener listener);
// Shows one. Where `replaces` is not empty, it takes the place of the one last shown with the same. Any thread.
void ShowNotification(uint64_t key, const std::string& title, const std::string& body, const std::string& replaces);
void CloseNotification(uint64_t key);

}  // namespace solar::gui
