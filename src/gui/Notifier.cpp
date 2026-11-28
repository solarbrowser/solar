/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// (macOS has its own file, NotifierMac.mm.)
#ifndef __APPLE__

#include "solar/gui/Notifier.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#if defined(__linux__)
#include "solar/gui/SdBus.h"
#elif defined(_WIN32) && __has_include(<winrt/Windows.UI.Notifications.h>)
#define SOLAR_WINRT_NOTIFICATIONS 1
#include <windows.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>
#pragma comment(lib, "windowsapp")
#pragma comment(lib, "advapi32")
#endif

namespace solar::gui {

namespace {

std::mutex g_listenerMutex;
NotificationListener g_listener;

void Tell(uint64_t key, const std::string& what, const std::string& activation = "") {
  std::lock_guard<std::mutex> lock(g_listenerMutex);
  if (g_listener) g_listener(key, what, activation);
}

struct Command {
  bool show = false;
  uint64_t key = 0;
  std::string title, body, replaces;
};

// What is asked, done in turn on one thread, which also hears what the system says back.
struct Queue {
  std::mutex mutex;
  std::condition_variable asked;
  std::deque<Command> commands;
  bool running = false;
};
Queue& TheQueue() {
  static Queue* queue = new Queue;  // (its thread may outlive the program's end)
  return *queue;
}

bool Next(Command& command, std::chrono::milliseconds wait) {
  Queue& queue = TheQueue();
  std::unique_lock<std::mutex> lock(queue.mutex);
  if (queue.commands.empty() && wait.count() > 0) queue.asked.wait_for(lock, wait);
  if (queue.commands.empty()) return false;
  command = std::move(queue.commands.front());
  queue.commands.pop_front();
  return true;
}

#if defined(__linux__)

constexpr const char* kService = "org.freedesktop.Notifications";
constexpr const char* kPath = "/org/freedesktop/Notifications";

struct Linux {
  SdBus sd{};
  Bus* bus = nullptr;
  std::map<uint32_t, uint64_t> keys;          // the server's number of a notification shown, to the caller's key
  std::map<std::string, uint32_t> replacing;  // what `replaces` names, to the server's number
  std::map<uint32_t, std::string> tokens;

  static int Closed(Message* message, void* self, BusError*) {
    Linux& at = *static_cast<Linux*>(self);
    uint32_t id = 0, reason = 0;
    if (at.sd.read(message, "uu", &id, &reason) < 0) return 0;
    const auto found = at.keys.find(id);
    if (found != at.keys.end()) {
      Tell(found->second, "close");
      at.keys.erase(found);
    }
    at.tokens.erase(id);
    return 0;
  }
  static int Invoked(Message* message, void* self, BusError*) {
    Linux& at = *static_cast<Linux*>(self);
    uint32_t id = 0;
    const char* action = nullptr;
    if (at.sd.read(message, "us", &id, &action) < 0) return 0;
    const auto found = at.keys.find(id);
    if (found != at.keys.end()) Tell(found->second, "click", at.tokens[id]);
    return 0;
  }
  static int Token(Message* message, void* self, BusError*) {
    Linux& at = *static_cast<Linux*>(self);
    uint32_t id = 0;
    const char* token = nullptr;
    if (at.sd.read(message, "us", &id, &token) >= 0 && token && at.keys.count(id)) at.tokens[id] = token;
    return 0;
  }

  bool Open() {
    if (!sd.Open() || sd.openUser(&bus) < 0) return false;
    sd.setCallTimeout(bus, 5'000'000);
    sd.matchSignal(bus, nullptr, kService, kPath, kService, "NotificationClosed", &Closed, this);
    sd.matchSignal(bus, nullptr, kService, kPath, kService, "ActionInvoked", &Invoked, this);
    sd.matchSignal(bus, nullptr, kService, kPath, kService, "ActivationToken", &Token, this);
    return true;
  }

  // (The body may be read as markup: it is given as text.)
  static std::string Escaped(const std::string& text) {
    std::string out;
    for (const char c : text) {
      if (c == '&') out += "&amp;";
      else if (c == '<') out += "&lt;";
      else if (c == '>') out += "&gt;";
      else out += c;
    }
    return out;
  }

  void Do(const Command& command) {
    BusError error;
    if (!command.show) {
      for (const auto& [id, key] : keys) {
        if (key == command.key) {
          sd.callMethod(bus, kService, kPath, kService, "CloseNotification", &error, nullptr, "u", id);
          sd.errorFree(&error);
          break;
        }
      }
      return;
    }
    uint32_t before = 0;
    if (!command.replaces.empty()) {
      const auto found = replacing.find(command.replaces);
      if (found != replacing.end()) before = found->second;
    }
    const std::string body = Escaped(command.body);
    Message* reply = nullptr;
    // (One action, "default", which a click on the notification itself invokes.)
    const int sent = sd.callMethod(bus, kService, kPath, kService, "Notify", &error, &reply, "susssasa{sv}i", "Solar", before, "", command.title.c_str(), body.c_str(), 2, "default", "Open", 0, -1);
    sd.errorFree(&error);
    uint32_t id = 0;
    const bool shown = sent >= 0 && sd.read(reply, "u", &id) >= 0 && id != 0;
    if (reply) sd.messageUnref(reply);
    if (!shown) return Tell(command.key, "error");
    keys[id] = command.key;
    if (!command.replaces.empty()) replacing[command.replaces] = id;
    Tell(command.key, "show");
  }
};

void Run() {
  Linux system;
  const bool open = system.Open();
  for (;;) {
    Command command;
    while (Next(command, std::chrono::milliseconds(open ? 0 : 1000))) {
      if (open) system.Do(command);
      else if (command.show) Tell(command.key, "error");
    }
    if (!open) continue;
    int done;
    while ((done = system.sd.process(system.bus, nullptr)) > 0) {
    }
    system.sd.wait(system.bus, 50'000);
  }
}

#elif defined(SOLAR_WINRT_NOTIFICATIONS)

constexpr const wchar_t* kApplication = L"SolarBrowser";

// A program that is not installed as a package says who it is in the registry, or its toasts are not shown.
void Register() {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\AppUserModelId\\SolarBrowser", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
  const wchar_t name[] = L"Solar";
  RegSetValueExW(key, L"DisplayName", 0, REG_SZ, reinterpret_cast<const BYTE*>(name), sizeof(name));
  RegCloseKey(key);
}

void Run() {
  using namespace winrt::Windows::UI::Notifications;
  winrt::init_apartment();
  Register();
  std::map<uint64_t, ToastNotification> shown;
  for (;;) {
    Command command;
    if (!Next(command, std::chrono::milliseconds(1000))) continue;
    try {
      const ToastNotifier notifier = ToastNotificationManager::CreateToastNotifier(kApplication);
      if (!command.show) {
        const auto found = shown.find(command.key);
        if (found != shown.end()) {
          notifier.Hide(found->second);
          shown.erase(found);
        }
        continue;
      }
      const auto xml = ToastNotificationManager::GetTemplateContent(ToastTemplateType::ToastText02);
      const auto texts = xml.GetElementsByTagName(L"text");
      texts.Item(0).AppendChild(xml.CreateTextNode(winrt::to_hstring(command.title)));
      texts.Item(1).AppendChild(xml.CreateTextNode(winrt::to_hstring(command.body)));
      ToastNotification toast(xml);
      if (!command.replaces.empty()) toast.Tag(winrt::to_hstring(std::to_string(std::hash<std::string>{}(command.replaces))));
      const uint64_t key = command.key;
      toast.Activated([key](const auto&, const auto&) { Tell(key, "click"); });
      toast.Dismissed([key](const auto&, const auto&) { Tell(key, "close"); });
      notifier.Show(toast);
      shown.insert_or_assign(key, toast);
      Tell(key, "show");
    } catch (const winrt::hresult_error&) {
      if (command.show) Tell(command.key, "error");
    }
  }
}

#else

void Run() {
  for (;;) {
    Command command;
    if (Next(command, std::chrono::milliseconds(1000)) && command.show) Tell(command.key, "error");
  }
}

#endif

void Ask(Command command) {
  Queue& queue = TheQueue();
  {
    std::lock_guard<std::mutex> lock(queue.mutex);
    queue.commands.push_back(std::move(command));
    if (!queue.running) {
      queue.running = true;
      std::thread(Run).detach();
    }
  }
  queue.asked.notify_one();
}

}  // namespace

void SetNotificationListener(NotificationListener listener) {
  std::lock_guard<std::mutex> lock(g_listenerMutex);
  g_listener = std::move(listener);
}

void ShowNotification(uint64_t key, const std::string& title, const std::string& body, const std::string& replaces) { Ask(Command{true, key, title, body, replaces}); }

void CloseNotification(uint64_t key) { Ask(Command{false, key, "", "", ""}); }

}  // namespace solar::gui

#endif  // __APPLE__
