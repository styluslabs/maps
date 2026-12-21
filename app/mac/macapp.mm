// macOS: MapsApp platform hooks and location (Core Location); platform layer is ugui/platforms/macmain.mm,
//  appMain() and desktop (Linux, Windows, and macOS) parts are in appmain.cpp
// MacTypes.h (Point, Rect, normal) and CarbonCore AIFF.h (MarkerID) types conflict w/ usvg and Tangram types
#define Point MacTypes_Point
#define Rect MacTypes_Rect
#define normal MacTypes_normal
#define MarkerID AIFF_MarkerID
#import <CoreLocation/CoreLocation.h>
#undef Point
#undef Rect
#undef normal
#undef MarkerID

#include "mapsapp.h"
#include "ugui/svggui_platform.h"
#include "util.h"
#include "log.h"

// Core Location: location permission requires app bundle w/ NSLocationUsageDescription in Info.plist (when run
//  from terminal, macOS attributes the request to the terminal app)
@interface MapsLocationMgr : NSObject<CLLocationManagerDelegate>
@property (nonatomic, strong) CLLocationManager* locationManager;
@property (nonatomic) BOOL enabled;
@end

@implementation MapsLocationMgr

- (BOOL)canGetLocation
{
  CLAuthorizationStatus status = self.locationManager.authorizationStatus;
  return status == kCLAuthorizationStatusAuthorizedAlways;  // only "Always" (== AuthorizedWhenInUse) on macOS
}

- (void)start
{
  self.enabled = YES;
  if(!self.locationManager) {
    self.locationManager = [[CLLocationManager alloc] init];  // delegate is called on this (main) thread
    self.locationManager.delegate = self;
    self.locationManager.desiredAccuracy = kCLLocationAccuracyBest;
  }
  if(self.locationManager.authorizationStatus == kCLAuthorizationStatusNotDetermined)
    [self.locationManager requestWhenInUseAuthorization];  // prompt; start in didChangeAuthorization
  else if([self canGetLocation])
    [self.locationManager startUpdatingLocation];
}

- (void)stop
{
  self.enabled = NO;
  [self.locationManager stopUpdatingLocation];
}

- (void)locationManagerDidChangeAuthorization:(CLLocationManager*)manager
{
  if(self.enabled && [self canGetLocation])
    [self.locationManager startUpdatingLocation];
}

- (void)locationManager:(CLLocationManager*)manager didUpdateLocations:(NSArray<CLLocation*>*)locations
{
  for(CLLocation* cl in locations) {
    // invalid course, speed are < 0 (as on iOS)
    Location loc{cl.timestamp.timeIntervalSince1970, cl.coordinate.latitude, cl.coordinate.longitude,
        float(cl.horizontalAccuracy), cl.altitude, float(cl.verticalAccuracy), float(cl.course),
        float(cl.courseAccuracy), float(cl.speed), float(cl.speedAccuracy)};
    // called from Cocoa run loop (inside platformProcessEvents()), so queue for app thread
    platformRunOnAppThread([loc](){ if(MapsApp::inst) { MapsApp::inst->updateLocation(loc); } });
  }
}

- (void)locationManager:(CLLocationManager*)manager didFailWithError:(NSError*)error
{
  if(error.code != kCLErrorLocationUnknown)  // LocationUnknown is temporary
    LOGW("Core Location error: %s", error.localizedDescription.UTF8String);
}

@end

// created when sensors are first enabled (app thread, from MapsApp::start())
static MapsLocationMgr* locationMgr = nil;

void MapsApp::setSensorsEnabled(int sensors)
{
  bool enabled = sensors != 0;  // no barometer, motion sensors on Mac
  if(!locationMgr && enabled)
    locationMgr = [[MapsLocationMgr alloc] init];
  if(!locationMgr) { return; }
  if(enabled) { [locationMgr start]; }
  else { [locationMgr stop]; }
}
