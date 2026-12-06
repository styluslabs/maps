#pragma once

#include "ugui/svggui_platform.h"

#ifdef __cplusplus
#include <functional>

// C++ fns available only in ioshelper.mm
typedef std::function<void(int status)> PhotoPermissionFn;
void iosPlatform_getPhotosPermission(PhotoPermissionFn callback);
typedef std::function<void(const char* name, const char* path, double lng, double lat, double alt, double ctime)> AddGeoTaggedPhotoFn;
int iosPlatform_getGeoTaggedPhotos(int64_t sinceTimestamp, AddGeoTaggedPhotoFn callback);
typedef std::function<void(const void* data, size_t len, float orientation)> GetPhotoFn;
void iosPlatform_getPhotoData(const char* localId, GetPhotoFn callback);

extern "C" {
#endif

// iOS -> app; in iosApp.cpp
void iosApp_filePicked(const char* path, const char* url);
void iosApp_updateLocation(double time, double lat, double lng, float poserr,
    double alt, float alterr, float dir, float direrr, float spd, float spderr);
void iosApp_updateOrientation(double time, float azimuth, float pitch, float roll);
void iosApp_updatePressure(double time, float hPa);  // time in seconds since epoch
void iosApp_updateSteps(double time, int nsteps);

// app -> iOS; in ioshelper.mm
void iosPlatform_pickDocument();
void iosPlatform_exportDocument(const char* filename);
void iosPlatform_setSensorsEnabled(int sensors);
void iosPlatform_setServiceState(int state, float intervalSec, float minDist);
void iosPlatform_excludeFromBackup(const char* url);
void iosPlatform_releaseSecuredURL(const char* url);

#ifdef __cplusplus
}
#endif
