// iOS: MapsApp platform hooks and callbacks from ioshelper.mm; platform layer is ugui/platforms/iosApp.mm and
//  appMain() is in mapsapp.cpp
#include "iosApp.h"
#include "ugui/platforms/iosApp.h"
#include "mapsapp.h"
#include "tracks.h"
#include "ugui/svggui.h"
#include "ulib/fileutil.h"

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

void MapsApp::saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback)
{
  if(filters.empty()) return;
  FSPath filePath(MapsApp::baseDir, "temp/" + name + "." + filters.front().spec);
  createPath(filePath.parentPath());
  callback(filePath.c_str());
  if(!filePath.exists()) return;

  iosPlatform_exportDocument(filePath.c_str());
}

bool MapsApp::openURL(const char* url) { return platformOpenURL(url); }

void MapsApp::notifyStatusBarBG(bool isLight)
{
  iosPlatform_setStatusBarStyle(!isLight);  // light content (text) for dark background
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

// platform gives insets in pixels; convert to UI units
void MapsApp::getSafeAreaInsets(float *top, float *bottom)
{
  float t = 0, b = 0;
  iosPlatform_getSafeAreaInsets(&t, &b, NULL, NULL);
  if(top) *top = t/MapsApp::gui->paintScale;
  if(bottom) *bottom = b/MapsApp::gui->paintScale;
}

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

class IOSFile : public PlatformFile
{
public:
  std::string mPath;
  std::string securedURL;
  IOSFile(std::string _path, std::string _url = "") : mPath(_path), securedURL(_url) {}
  ~IOSFile() override { if(!securedURL.empty()) iosPlatform_releaseSecuredURL(securedURL.c_str()); }
  std::string fsPath() const override { return mPath; }
  std::string sqliteURI() const override { return sqliteFileURI(mPath); }
  std::vector<char> readAll() const override {
    std::vector<char> buff;
    readFile(&buff, mPath.c_str());
    return buff;
  }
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
  platformRunOnAppThread([=](){
    MapsApp::inst->updateLocation(Location{time, lat, lng, poserr, alt, alterr, dir, direrr, spd, spderr});
  });
}

void iosApp_updatePressure(double time, float hPa)
{
  platformRunOnAppThread([=](){ MapsApp::inst->mapsTracks->updatePressure(time, hPa); });
}

void iosApp_updateSteps(double time, int nsteps)
{
  platformRunOnAppThread([=](){ MapsApp::inst->mapsTracks->updateSteps(time, nsteps); });
}

void iosApp_updateOrientation(double time, float azimuth, float pitch, float roll)
{
  platformRunOnAppThread([=](){ MapsApp::inst->updateOrientation(time, azimuth, pitch, roll); });
}
