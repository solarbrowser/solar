/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The position by CoreLocation. macOS asks the user itself the first time, and only for a program that says why in its Info.plist (NSLocationWhenInUseUsageDescription): a bare
// binary that is not in an application bundle is likely to be refused.

#import <CoreLocation/CoreLocation.h>
#import <Foundation/Foundation.h>

#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "solar/gui/Location.h"

@interface SolarLocation : NSObject <CLLocationManagerDelegate>
@property(nonatomic) BOOL done;
@property(nonatomic) BOOL found;
@property(nonatomic, copy) NSString* answer;
@end

@implementation SolarLocation
- (void)locationManager:(CLLocationManager*)manager didUpdateLocations:(NSArray<CLLocation*>*)locations {
  CLLocation* at = locations.lastObject;
  if (!at) return;
  self.answer = [NSString stringWithFormat:@"%.8f %.8f %.1f", at.coordinate.latitude, at.coordinate.longitude, at.horizontalAccuracy];
  self.found = YES;
  self.done = YES;
}
- (void)locationManager:(CLLocationManager*)manager didFailWithError:(NSError*)error {
  if (error.code == kCLErrorLocationUnknown) return;  // (it goes on trying)
  self.answer = error.code == kCLErrorDenied ? @"1 User denied Geolocation" : [@"2 " stringByAppendingString:error.localizedDescription];
  self.done = YES;
}
@end

namespace solar::gui {

void LocatePosition(std::function<void(bool, std::string)> done) {
  std::thread([done = std::move(done)] {
    @autoreleasepool {
      // (The delegate is called on the run loop of the thread that made the manager: this one's, run until it is.)
      SolarLocation* delegate = [[SolarLocation alloc] init];
      CLLocationManager* manager = [[CLLocationManager alloc] init];
      manager.delegate = delegate;
      manager.desiredAccuracy = kCLLocationAccuracyBest;
      if (@available(macOS 10.15, *)) [manager requestWhenInUseAuthorization];
      [manager startUpdatingLocation];
      NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:20];
      while (!delegate.done && deadline.timeIntervalSinceNow > 0) {
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
      }
      [manager stopUpdatingLocation];
      if (!delegate.done) done(false, "3 Timeout expired");
      else done(delegate.found, std::string(delegate.answer.UTF8String));
    }
  }).detach();
}

}  // namespace solar::gui
