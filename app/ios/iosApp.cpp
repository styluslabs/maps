// iOS: MapsApp platform hooks, iOS parts of appMain(), and callbacks from ioshelper.mm; platform layer is
//  ugui/platforms/iosApp.mm and appMain() is in mapsapp.cpp
#include "iosApp.h"
#include "ugui/platforms/iosApp.h"
#include "mapsapp.h"
#include "tracks.h"
#include "ugui/svggui.h"
#include "ulib/fileutil.h"

namespace Tangram {
Platform* createiOSPlatform();  // iosPlatform.h is an Objective-C header
}

// appMain() parts
bool appInitConfig(int argc, char* argv[], PlatformConfig& cfg)
{
  // documents folder for config, cache, etc.; platform sets working dir to app bundle
  MapsApp::baseDir = FSPath(getenv("HOME"), "Documents/").path;
  MapsApp::loadConfig(FSPath(canonicalPath("./"), "assets/").c_str());
  return true;
}

Platform* appCreatePlatform(SDL_Window* win, float* dpi)
{
  SDL_GetDisplayDPI(0, dpi, NULL, NULL);
  return Tangram::createiOSPlatform();
}

void appStarted(MapsApp* app)
{
  // docs say ~/Library/Caches can be cleared by iOS, so tiles should not be stored there!
  iosPlatform_excludeFromBackup("cache");
  iosPlatform_excludeFromBackup("fts1.sqlite");
}

void appFrameDone(MapsApp* app, bool frameDrawn) {}

// callbacks from UIKit run on the main thread (the app thread) inside platformProcessEvents(), so queue them
//  to run after it returns, as the platform layer does for events

// open file dialog
static MapsApp::PlatformFileFn_t openFileCallback;

// filters ignored for now
void MapsApp::openFileDialog(std::vector<FileDialogFilter_t>, PlatformFileFn_t callback)
{
  openFileCallback = callback;
  iosPlatform_pickDocument();
}

void MapsApp::pickFolderDialog(FilePathFn_t callback, bool readonly)
{
  // ... not used on iOS (photos are loaded with PhotoKit API)
}

// saveFileDialog() (mapsapp.cpp) writes file to temp folder
void MapsApp::exportFile(const char* path, const char* mimeType, const char* title)
{
  iosPlatform_exportDocument(path);
}

void MapsApp::setSensorsEnabled(int sensors)
{
  iosPlatform_setSensorsEnabled(sensors);
}

void MapsApp::setServiceState(int state, float intervalSec, float minDist)
{
  iosPlatform_setServiceState(state, intervalSec, minDist);
}

// iOS shows location indicator in status bar instead of a notification
void MapsApp::updateServiceNotification(const char* text, int64_t startMs) {}

static void copyRecursive(FSPath src, FSPath dest, bool replace = false)
{
  if(isDirectory(src.c_str())) {
    if(!dest.exists())
      createDir(dest.path);
    for(auto& f : lsDirectory(src))
      copyRecursive(src.child(f), dest.child(f), replace);
  }
  else if(replace || !dest.exists()) {
    copyFile(src, dest);
  }
}

void MapsApp::extractAssets(const char* assetPath)
{
  copyRecursive(assetPath, MapsApp::baseDir, true);
}

// file picked w/ document picker; security scoped URL (if any) is released when file is closed
class IOSFile : public PathFile
{
public:
  std::string securedURL;
  IOSFile(std::string _path, std::string _url = "") : PathFile(_path), securedURL(_url) {}
  ~IOSFile() override { if(!securedURL.empty()) iosPlatform_releaseSecuredURL(securedURL.c_str()); }
};

void iosApp_filePicked(const char* path, const char* url)
{
  auto* file = new IOSFile(path, url);
  if(openFileCallback)
    platformRunOnAppThread([file, cb=std::move(openFileCallback)](){ cb(std::unique_ptr<IOSFile>(file)); });
  else
    delete file;
  openFileCallback = {};
}

void iosApp_updateLocation(double time, double lat, double lng, float poserr,
    double alt, float alterr, float dir, float direrr, float spd, float spderr)
{
  MapsApp::queueFromPlatform([=](){
    MapsApp::inst->updateLocation(Location{time, lat, lng, poserr, alt, alterr, dir, direrr, spd, spderr});
  });
}

void iosApp_updatePressure(double time, float hPa)
{
  MapsApp::queueFromPlatform([=](){ MapsApp::inst->mapsTracks->updatePressure(time, hPa); });
}

void iosApp_updateSteps(double time, int nsteps)
{
  MapsApp::queueFromPlatform([=](){ MapsApp::inst->mapsTracks->updateSteps(time, nsteps); });
}

void iosApp_updateOrientation(double time, float azimuth, float pitch, float roll)
{
  MapsApp::queueFromPlatform([=](){ MapsApp::inst->updateOrientation(time, azimuth, pitch, roll); });
}
