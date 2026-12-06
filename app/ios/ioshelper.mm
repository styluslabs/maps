// iOS specific app code (app runs on main thread, so UIKit can be used directly): location and motion sensors,
//  document picker, Photos
#include "iosApp.h"
#include "ugui/platforms/iosApp.h"

#import <CoreLocation/CoreLocation.h>
#import <CoreMotion/CoreMotion.h>
#import <Photos/Photos.h>
#import <PhotosUI/PhotosUI.h>

#pragma mark "Location manager"

@interface MapsLocationMgr : NSObject<CLLocationManagerDelegate>
  @property (nonatomic, strong) CLLocationManager *locationManager;
  @property (nonatomic, strong) CMAltimeter *altimeter;
  @property (nonatomic, strong) CMPedometer *pedometer;
  @property (nonatomic) NSInteger pedometerSteps;
  @property (nonatomic) BOOL baroEnabled;  // set by native code (config tracks.baro_altitude)
//@property (nonatomic, strong) NSString *instanceName;
@end

@implementation MapsLocationMgr

//- (instancetype)init:(NSString *)instanceNameString {
//    self = [super init];
//    if (self) {
//        self.instanceName = instanceNameString;
//    }
//    return self;
//}

- (BOOL)canGetLocation {
  return [CLLocationManager locationServicesEnabled] && (
      [CLLocationManager authorizationStatus] == kCLAuthorizationStatusAuthorizedAlways ||
      [CLLocationManager authorizationStatus] == kCLAuthorizationStatusAuthorizedWhenInUse);
}

- (void)startSensors {
    if(!self.locationManager) {
        self.locationManager = [[CLLocationManager alloc] init];
        self.locationManager.delegate = self;
        self.locationManager.showsBackgroundLocationIndicator = YES;
    }
    //self.locationManager.desiredAccuracy = kCLLocationAccuracyBest;
    //self.locationManager.distanceFilter = 1.0;
    if ([self canGetLocation]) {
        [self.locationManager startUpdatingLocation];
    } else {
        [self.locationManager requestWhenInUseAuthorization];
    }
    [self.locationManager startUpdatingHeading];
    [self startAltimeter];
}

- (void)stopSensors {
    [self.locationManager stopUpdatingLocation];
    [self.locationManager stopUpdatingHeading];
    [self.altimeter stopRelativeAltitudeUpdates];
}

// barometer for altitude whenever location is on (keeps running in background while recording); first use shows
//  motion permission prompt (NSMotionUsageDescription)
- (void)startAltimeter {
  [self.altimeter stopRelativeAltitudeUpdates];
  if(!self.baroEnabled || ![CMAltimeter isRelativeAltitudeAvailable]) return;
  if(!self.altimeter)
    self.altimeter = [[CMAltimeter alloc] init];
  [self.altimeter startRelativeAltitudeUpdatesToQueue:[NSOperationQueue mainQueue]
      withHandler:^(CMAltitudeData* data, NSError* error) {
    if(!data) return;
    // CMLogItem.timestamp is systemUptime clock (which stops during sleep), so convert using current offset
    NSTimeInterval t0 = [[NSDate date] timeIntervalSince1970] - [[NSProcessInfo processInfo] systemUptime];
    iosApp_updatePressure(t0 + data.timestamp, 10*data.pressure.floatValue);  // pressure in kPa
  }];
}

// state: MapsApp::setServiceState() flags (0 to stop)
- (void)setBackgroundState:(int)state {
  BOOL enabled = state ? YES : NO;
  if(enabled && [CLLocationManager authorizationStatus] != kCLAuthorizationStatusAuthorizedAlways)
    [self.locationManager requestAlwaysAuthorization];
  self.locationManager.allowsBackgroundLocationUpdates = enabled;
  self.locationManager.pausesLocationUpdatesAutomatically = !enabled;
  enabled ? [self startMotionSensors:state] : [self stopMotionSensors];
}

// pedometer (stationary detection) while recording (altimeter runs w/ location, see startAltimeter)
- (void)startMotionSensors:(int)state {
  [self stopMotionSensors];
  if((state & 4) && [CMPedometer isStepCountingAvailable]) {  // SERVICE_STEPS
    if(!self.pedometer)
      self.pedometer = [[CMPedometer alloc] init];
    self.pedometerSteps = 0;
    // handler is called on a background queue w/ cumulative step count
    [self.pedometer startPedometerUpdatesFromDate:[NSDate date] withHandler:^(CMPedometerData* data, NSError* error) {
      if(!data) return;
      NSInteger steps = data.numberOfSteps.integerValue;
      dispatch_async(dispatch_get_main_queue(), ^{
        if(steps > self.pedometerSteps)
          iosApp_updateSteps(data.endDate.timeIntervalSince1970, int(steps - self.pedometerSteps));
        self.pedometerSteps = steps;
      });
    }];
  }
}

- (void)stopMotionSensors {
  [self.pedometer stopPedometerUpdates];
}

- (void)locationManager:(CLLocationManager *)manager didChangeAuthorizationStatus:(CLAuthorizationStatus)status {
    if ([self canGetLocation]) {
        [self.locationManager startUpdatingLocation];
    }
}

- (void)locationManager:(CLLocationManager *)manager didUpdateLocations:(NSArray *)locations {
    for(CLLocation* loc in locations) {  //[locations lastObject];
        //loc.courseAccuracy - iOS 13.4 only
        iosApp_updateLocation(loc.timestamp.timeIntervalSince1970, loc.coordinate.latitude, loc.coordinate.longitude,
            loc.horizontalAccuracy, loc.altitude, loc.verticalAccuracy, loc.course, 0, loc.speed, loc.speedAccuracy);
    }
}

- (void)locationManager:(CLLocationManager *)manager didUpdateHeading:(CLHeading *)newHeading {
    iosApp_updateOrientation(newHeading.timestamp.timeIntervalSince1970, newHeading.trueHeading, 0, 0);
}

@end

// MapsLocationMgr is created when sensors are first enabled
static MapsLocationMgr* mapsLocationMgr = nil;

static MapsLocationMgr* getLocationMgr()
{
  if(!mapsLocationMgr) { mapsLocationMgr = [[MapsLocationMgr alloc] init]; }
  return mapsLocationMgr;
}

static UIViewController* viewController()
{
  return (__bridge UIViewController*)iosPlatform_viewController();
}

#pragma mark "Document picker"
// Document picker
@interface DocumentPicker : UIDocumentPickerViewController
@end

@interface DocumentPicker () <UIDocumentPickerDelegate>
@end

@implementation DocumentPicker

- (void)documentPicker:(UIDocumentPickerViewController*)picker didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls
{
  if(picker.documentPickerMode != UIDocumentPickerModeOpen) return;
  NSURL* url = urls.firstObject;
  NSLog(@"Picked document URL: %@ Path: %@", url.absoluteString, url.path);
  if (access(url.path.UTF8String, R_OK) == 0) {
    iosApp_filePicked(url.path.UTF8String, "");
  } else {
    [url startAccessingSecurityScopedResource];
    iosApp_filePicked(url.path.UTF8String, url.absoluteString.UTF8String);
    //NSData* data = [NSData dataWithContentsOfURL:url];  // options:NSDataReadingMappedAlways error:nil];

    //void* buffer = malloc(data.length);
    //memcpy(buffer, data.bytes, data.length);
    //[url stopAccessingSecurityScopedResource];

    //iosApp_openFileData(buffer, data.length);
  }
}

@end

void iosPlatform_releaseSecuredURL(const char* url)
{
  NSURL* nsurl = [NSURL URLWithString:@(url)];
  [nsurl stopAccessingSecurityScopedResource];
}

void iosPlatform_pickDocument()
{
  DocumentPicker *documentPicker = [[DocumentPicker alloc]
                                    initWithDocumentTypes:@[@"public.data"] inMode:UIDocumentPickerModeOpen];
  documentPicker.delegate = documentPicker;
  documentPicker.modalPresentationStyle = UIModalPresentationFormSheet;
  [viewController() presentViewController:documentPicker animated:YES completion:nil];
}

void iosPlatform_exportDocument(const char* filename)
{
  NSURL* url = [NSURL fileURLWithPath:@(filename)];
  DocumentPicker *documentPicker = [[DocumentPicker alloc]
                                    initWithURL:url inMode:UIDocumentPickerModeExportToService];
  documentPicker.delegate = documentPicker;
  documentPicker.modalPresentationStyle = UIModalPresentationFormSheet;
  [viewController() presentViewController:documentPicker animated:YES completion:nil];
}

// sensors: MapsApp::SENSOR_* flags (0 to disable)
void iosPlatform_setSensorsEnabled(int sensors)
{
  MapsLocationMgr* mgr = getLocationMgr();
  mgr.baroEnabled = (sensors & 2) ? YES : NO;  // SENSOR_BARO
  sensors ? [mgr startSensors] : [mgr stopSensors];
}

void iosPlatform_setServiceState(int state, float intervalSec, float minDist)
{
  [getLocationMgr() setBackgroundState:state];
}

void iosPlatform_excludeFromBackup(const char* url)
{
  NSArray* paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
  NSString* documentsPath = [paths firstObject];
  NSString* cacheFolderPath = [documentsPath stringByAppendingPathComponent:@(url)];
  NSURL* nsurl = [NSURL fileURLWithPath:cacheFolderPath];
  NSError* nserror = nil;
  if(![nsurl setResourceValue:@(YES) forKey:NSURLIsExcludedFromBackupKey error:&nserror]) {
    NSLog(@"Error excluding %@ from backup: %@", nsurl, nserror);
  }
}

// photos

void iosPlatform_getPhotosPermission(PhotoPermissionFn callback)
{
  if(@available(iOS 14, *)) {
    PHAuthorizationStatus status = [PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelReadWrite];
    if(status == PHAuthorizationStatusAuthorized) { callback(2); return; }

    dispatch_async(dispatch_get_main_queue(), ^{
      if(status == PHAuthorizationStatusLimited) {
        [PHPhotoLibrary.sharedPhotoLibrary presentLimitedLibraryPickerFromViewController:viewController()];
        callback(1);
      } else {
        [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelReadWrite handler:^(PHAuthorizationStatus s) {
          callback(s == PHAuthorizationStatusAuthorized || s == PHAuthorizationStatusLimited ? 2 : 0);
        }];
      }
    });
  } else {
    if([PHPhotoLibrary authorizationStatus] == PHAuthorizationStatusAuthorized) { callback(2); return; }
    dispatch_async(dispatch_get_main_queue(), ^{
      [PHPhotoLibrary requestAuthorization:^(PHAuthorizationStatus status) {
        callback(status == PHAuthorizationStatusAuthorized ? 2 : 0);
      }];
    });
  }
}

int iosPlatform_getGeoTaggedPhotos(int64_t sinceTimestamp, AddGeoTaggedPhotoFn callback)
{
  NSDateFormatter* dateFormatter = [[NSDateFormatter alloc] init];
  [dateFormatter setDateFormat:@"YYYY-MM-dd HH:mm:ss"];
  PHFetchOptions* options = [[PHFetchOptions alloc] init];
  //options.sortDescriptors = @[[NSSortDescriptor sortDescriptorWithKey:@"creationDate" ascending:YES]];
  options.predicate = [NSPredicate predicateWithFormat:@"creationDate > %@",  //AND creationDate < %@
      [NSDate dateWithTimeIntervalSince1970:sinceTimestamp]];
  PHFetchResult<PHAsset*>* results = [PHAsset fetchAssetsWithMediaType:PHAssetMediaTypeImage options:options];
  for (PHAsset* asset in results) {
    if(!asset.location) continue;  // location property is marked as nullable
    CLLocationCoordinate2D loc = asset.location.coordinate;
    if(loc.longitude == 0 && loc.latitude == 0) continue;
    double alti = asset.location.altitude;
    NSString* name = [dateFormatter stringFromDate:asset.creationDate];  //[asset valueForKey:@"filename"];
    callback(name.UTF8String, asset.localIdentifier.UTF8String,
        loc.longitude, loc.latitude, std::isnan(alti) ? 0 : alti, asset.creationDate.timeIntervalSince1970);
  }
  return 1;
}

static float angleFromOrientation(UIImageOrientation imageOrientation)
{
  switch(imageOrientation) {
    case UIImageOrientationUp: return 0;
    case UIImageOrientationDown: return 180;
    case UIImageOrientationLeft: return 270;
    case UIImageOrientationRight: return 90;
    case UIImageOrientationUpMirrored: return -360;  // we use negative angle to indicate mirrored image
    case UIImageOrientationDownMirrored: return -180;
    case UIImageOrientationLeftMirrored: return -90;
    case UIImageOrientationRightMirrored: return -270;
  }
  return 0;
}

void iosPlatform_getPhotoData(const char* localId, GetPhotoFn callback)
{
  PHFetchResult<PHAsset*>* result = [PHAsset fetchAssetsWithLocalIdentifiers:@[@(localId)] options:nil];
  if(result.count == 0) {
    NSLog(@"No photo asset found for id %s", localId);
    return;
  }

  PHImageRequestOptions* opts = [[PHImageRequestOptions alloc] init];
  opts.deliveryMode = PHImageRequestOptionsDeliveryModeFastFormat;
  opts.networkAccessAllowed = YES;

  [[PHImageManager defaultManager] requestImageDataForAsset:result.firstObject options:opts
      resultHandler:^(NSData* imageData, NSString* dataUTI, UIImageOrientation orientation, NSDictionary* info) {
        callback(imageData.bytes, imageData.length, angleFromOrientation(orientation));
      }];
}
