/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The notification center. It only serves a program that is in an application bundle: a bare binary is told "error".

#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>

#include <map>
#include <mutex>
#include <string>

#include "solar/gui/Notifier.h"

namespace {
std::mutex g_mutex;
solar::gui::NotificationListener g_listener;
std::map<std::string, uint64_t> g_keys;  // the request's identifier, to the caller's key

void Tell(uint64_t key, const char* what) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_listener) g_listener(key, what, "");
}

NSString* Identifier(uint64_t key, const std::string& replaces) {
  const std::string name = replaces.empty() ? "solar-" + std::to_string(key) : "solar-tag-" + replaces;
  std::lock_guard<std::mutex> lock(g_mutex);
  g_keys[name] = key;
  return [NSString stringWithUTF8String:name.c_str()];
}
}  // namespace

@interface SolarNotifications : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation SolarNotifications
- (void)userNotificationCenter:(UNUserNotificationCenter*)center didReceiveNotificationResponse:(UNNotificationResponse*)response withCompletionHandler:(void (^)(void))done {
  uint64_t key = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_keys.find(response.notification.request.identifier.UTF8String);
    if (found != g_keys.end()) key = found->second;
  }
  if (key) Tell(key, [response.actionIdentifier isEqualToString:UNNotificationDismissActionIdentifier] ? "close" : "click");
  done();
}
@end

namespace solar::gui {

namespace {
UNUserNotificationCenter* Center() {
  if (![[NSBundle mainBundle] bundleIdentifier]) return nil;
  static SolarNotifications* delegate = [[SolarNotifications alloc] init];
  UNUserNotificationCenter* center = [UNUserNotificationCenter currentNotificationCenter];
  center.delegate = delegate;
  return center;
}
}  // namespace

void SetNotificationListener(NotificationListener listener) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_listener = std::move(listener);
}

void ShowNotification(uint64_t key, const std::string& title, const std::string& body, const std::string& replaces) {
  @autoreleasepool {
    UNUserNotificationCenter* center = Center();
    if (!center) return Tell(key, "error");
    UNMutableNotificationContent* content = [[UNMutableNotificationContent alloc] init];
    content.title = [NSString stringWithUTF8String:title.c_str()] ?: @"";
    content.body = [NSString stringWithUTF8String:body.c_str()] ?: @"";
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:Identifier(key, replaces) content:content trigger:nil];
    [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                          completionHandler:^(BOOL granted, NSError*) {
                            if (!granted) return Tell(key, "error");
                            [center addNotificationRequest:request withCompletionHandler:^(NSError* error) { Tell(key, error ? "error" : "show"); }];
                          }];
  }
}

void CloseNotification(uint64_t key) {
  @autoreleasepool {
    UNUserNotificationCenter* center = Center();
    if (!center) return;
    NSMutableArray<NSString*>* names = [NSMutableArray array];
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      for (const auto& [name, held] : g_keys) {
        if (held == key) [names addObject:[NSString stringWithUTF8String:name.c_str()]];
      }
    }
    [center removeDeliveredNotificationsWithIdentifiers:names];
    Tell(key, "close");
  }
}

}  // namespace solar::gui
