// Android: MapsApp platform hooks and app-specific JNI (com.styluslabs.maps.MapsLib, MapsActivity); platform layer
//  is ugui/platforms/androidApp.cpp (com.styluslabs.ugui.MainActivity, which MapsActivity extends) and appMain()
//  is in mapsapp.cpp
// - calls from Java (UI thread or other threads) are passed to the app thread w/ platformRunOnAppThread(); app
//  thread keeps running while there is no surface (and after activity is destroyed), e.g. for track recording
#include <jni.h>
#include <unistd.h>  // readlink
#include <fcntl.h>

#include "mapsapp.h"
#include "mapsearch.h"
#include "tracks.h"
#include "gaml/src/yaml.h"
#include "AndroidPlatform.h"
#include "JniHelpers.h"
#include "JniThreadBinding.h"

#include "ugui/svggui.h"
#include "ugui/svggui_platform.h"
#include "ulib/stringutil.h"
#include "ulib/fileutil.h"

using Tangram::AndroidPlatform;
using Tangram::JniHelpers;

// Getting annotated stack traces:
// ~/android-sdk/ndk/23.1.7779620/ndk-stack -sym app/build/intermediates/merged_native_libs/release/out/lib/arm64-v8a/ -dump crash-1.txt

static jobject mapsActivityRef = nullptr;  // weak global ref
static jmethodID openFileMID = nullptr;
static jmethodID pickFolderMID = nullptr;
static jmethodID shareFileMID = nullptr;
static jmethodID notifyStatusBarBGMID = nullptr;
static jmethodID setSensorsEnabledMID = nullptr;
static jmethodID setServiceStateMID = nullptr;
static jmethodID updateNotificationMID = nullptr;
static jmethodID extractAssetsMID = nullptr;

// geo: URI received before first frame is drawn; searched for by appMain() after first frame (app thread only)
std::string androidInitialQuery;

// open file dialog
static MapsApp::PlatformFileFn_t openFileCallback;
static MapsApp::FilePathFn_t pickFolderCallback;

// filters ignored for now
void MapsApp::openFileDialog(std::vector<FileDialogFilter_t>, PlatformFileFn_t callback)
{
  openFileCallback = callback;
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jniEnv->CallVoidMethod(mapsActivityRef, openFileMID);
}

void MapsApp::pickFolderDialog(FilePathFn_t callback, bool readonly)
{
  pickFolderCallback = callback;
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jniEnv->CallVoidMethod(mapsActivityRef, pickFolderMID, readonly);
}

void MapsApp::saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback)
{
  if(filters.empty()) return;
  FSPath filePath(MapsApp::baseDir, "temp/" + name + "." + filters.front().spec);
  createPath(filePath.parentPath());
  callback(filePath.c_str());
  if(!filePath.exists()) return;

  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jstring jname = jniEnv->NewStringUTF(name.c_str());
  jstring jmimetype = jniEnv->NewStringUTF(filters.front().name);
  jstring jfilename = jniEnv->NewStringUTF(filePath.c_str());
  jniEnv->CallVoidMethod(mapsActivityRef, shareFileMID, jfilename, jmimetype, jname);
  jniEnv->DeleteLocalRef(jname);
  jniEnv->DeleteLocalRef(jmimetype);
  jniEnv->DeleteLocalRef(jfilename);
}

bool MapsApp::openURL(const char* url) { return platformOpenURL(url); }

void MapsApp::notifyStatusBarBG(bool isLight)
{
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jniEnv->CallVoidMethod(mapsActivityRef, notifyStatusBarBGMID, isLight);
}

void MapsApp::setSensorsEnabled(int sensors)
{
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jniEnv->CallVoidMethod(mapsActivityRef, setSensorsEnabledMID, sensors);
}

void MapsApp::setServiceState(int state, float intervalSec, float minDist)
{
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jniEnv->CallVoidMethod(mapsActivityRef, setServiceStateMID, state, intervalSec, minDist);
}

void MapsApp::updateServiceNotification(const char* text, int64_t startMs)
{
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jstring jtext = jniEnv->NewStringUTF(text);  // OK since text has no chars outside BMP
  jniEnv->CallVoidMethod(mapsActivityRef, updateNotificationMID, jtext, jlong(startMs));
  jniEnv->DeleteLocalRef(jtext);
}

void MapsApp::getSafeAreaInsets(float *top, float *bottom)
{
  int insetBottom = 0;
  android_getSafeAreaInsets(NULL, &insetBottom);
  if(top) { *top = 30; }
  if(bottom) { *bottom = std::max(16.0, insetBottom/gui->paintScale); }
}

void MapsApp::extractAssets(const char* assetPath)
{
  JniThreadBinding jniEnv(JniHelpers::getJVM());
  jstring jassetPath = jniEnv->NewStringUTF(assetPath);
  jniEnv->CallVoidMethod(mapsActivityRef, extractAssetsMID, jassetPath);
  jniEnv->DeleteLocalRef(jassetPath);
}

// actual status bar (or cutout) height; getSafeAreaInsets() top value is fixed for narrow layout
float android_getTopInset()
{
  int insetTop = 0;
  android_getSafeAreaInsets(&insetTop, NULL);
  return insetTop/MapsApp::gui->paintScale;
}

// calls from Java

#define JNI_FN(name) extern "C" JNIEXPORT void JNICALL Java_com_styluslabs_maps_MapsLib_##name

// called from MapsActivity.onCreate() before ugui MainActivity.onCreate() starts app thread (on first call)
JNI_FN(init)(JNIEnv* env, jclass, jobject mapsActivity, jobject assetManager, jstring extFileDir, jint versionCode)
{
  static const char* ctrlClassName = "com/styluslabs/maps/MapsActivity";
  if(mapsActivityRef) { env->DeleteWeakGlobalRef(mapsActivityRef); }
  mapsActivityRef = env->NewWeakGlobalRef(mapsActivity);

  // if user closes app (swipes off recent apps) while recording track, main activity will be destroyed but
  //  native code will keep running (MapsActivity.exitOnDestroy() returns false); new main activity will be
  //  created when user next opens the app
  if(MapsApp::platform) {
    static_cast<AndroidPlatform*>(MapsApp::platform)->onActivityCreated(env, mapsActivity, assetManager);
    return;
  }

  // method IDs (FindClass must be called from Java thread to find app classes)
  JavaVM* javaVM = NULL;
  env->GetJavaVM(&javaVM);
  JniHelpers::jniOnLoad(javaVM, NULL);  // pass NULL jniEnv to skip stuff used for full Android library
  AndroidPlatform::jniOnLoad(javaVM, env, ctrlClassName);
  jclass cls = env->FindClass(ctrlClassName);
  openFileMID = env->GetMethodID(cls, "openFile", "()V");
  pickFolderMID = env->GetMethodID(cls, "pickFolder", "(Z)V");
  shareFileMID = env->GetMethodID(cls, "shareFile", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
  notifyStatusBarBGMID = env->GetMethodID(cls, "notifyStatusBarBG", "(Z)V");
  setSensorsEnabledMID = env->GetMethodID(cls, "setSensorsEnabled", "(I)V");
  setServiceStateMID = env->GetMethodID(cls, "setServiceState", "(IFF)V");
  updateNotificationMID = env->GetMethodID(cls, "updateNotification", "(Ljava/lang/String;J)V");
  extractAssetsMID = env->GetMethodID(cls, "extractAssets", "(Ljava/lang/String;)V");
  env->DeleteLocalRef(cls);

  MapsApp::baseDir = JniHelpers::stringFromJavaString(env, extFileDir) + "/";
  MapsApp::loadConfig(MapsApp::baseDir.c_str());
  MapsApp::platform = new AndroidPlatform(env, mapsActivity, assetManager);
}

// run fn on app thread; before MapsApp is created (e.g. for calls from onCreate/onResume while platformInit()
//  waits for surface), queue it to run with first frame, as before
static void runOnApp(std::function<void()> fn)
{
  platformRunOnAppThread([fn=std::move(fn)]() mutable {
    if(MapsApp::inst) { fn(); }
    else { MapsApp::taskQueue.push_back(std::move(fn)); }
  });
}

JNI_FN(onTrimMemory)(JNIEnv* env, jclass, jint level)
{
  // ComponentCallbacks2: TRIM_MEMORY_UI_HIDDEN = 20, TRIM_MEMORY_BACKGROUND = 40, TRIM_MEMORY_COMPLETE = 80
  //  (onLowMemory()); RUNNING_* levels < 20 are deprecated and not sent since API 34
  if(level < 20) { return; }
  runOnApp([=](){ MapsApp::inst->onLowMemory(level >= 80); });
}

JNI_FN(onLowPower)(JNIEnv* env, jclass, jint state)
{
  runOnApp([=](){ MapsApp::inst->onLowPower(state); });
}

JNI_FN(onUrlComplete)(JNIEnv* env, jclass, jlong handle, jbyteArray data, jstring err)
{
  static_cast<AndroidPlatform*>(MapsApp::platform)->onUrlComplete(env, handle, data, err);
}

JNI_FN(updateLocation)(JNIEnv* env, jclass, jint provider, long time, double lat, double lng, float poserr,
    double alt, float alterr, float dir, float direrr, float spd, float spderr)
{
  runOnApp([=](){
    MapsApp* app = MapsApp::inst;
    // provider: 1 = gps, 2 = fused; x -1 if no GPS fix; if we have GPS fix, discard either fused or GPS locs
    if(app->cfg()["use_fused_location"].as<bool>(false) ? provider == 1 : provider == 2) { return; }
    app->updateLocation(Location{time/1000.0, lat, lng, poserr, alt, alterr, dir, direrr, spd, spderr});
  });
}

JNI_FN(updateOrientation)(JNIEnv* env, jclass, jlong nsec, jfloat azimuth, jfloat pitch, jfloat roll)
{
  runOnApp([=](){
    MapsApp::inst->updateOrientation(nsec/1.0E9, azimuth*180/M_PI, pitch*180/M_PI, roll*180/M_PI);
  });
}

// time in seconds since epoch; pressure in hPa
JNI_FN(updatePressure)(JNIEnv* env, jclass, jdouble time, jfloat hPa)
{
  runOnApp([=](){ MapsApp::inst->mapsTracks->updatePressure(time, hPa); });
}

JNI_FN(updateSteps)(JNIEnv* env, jclass, jdouble time, jint nsteps)
{
  runOnApp([=](){ MapsApp::inst->mapsTracks->updateSteps(time, nsteps); });
}

JNI_FN(updateGpsStatus)(JNIEnv* env, jclass, int satsVisible, int satsUsed)
{
  runOnApp([=](){ MapsApp::inst->updateGpsStatus(satsVisible, satsUsed); });
}

JNI_FN(handleUri)(JNIEnv* env, jclass, jstring juri)
{
  std::string uri = JniHelpers::stringFromJavaString(env, juri);
  if(!StringRef(uri).startsWith("geo:")) { return; }
  platformRunOnAppThread([uri](){
    // app not fully initialized until after first frame
    if(MapsApp::inst && androidInitialQuery.empty() && MapsApp::inst->mapsSearch)
      MapsApp::inst->mapsSearch->doSearch(uri);
    else
      androidInitialQuery = uri;
  });
}

class AndroidFile : public PlatformFile
{
public:
  std::string mPath;
  int mFD = -1;
  AndroidFile(std::string _path, int _fd = -1) : mPath(_path), mFD(_fd) {
    if(mFD >= 0 && FSPath(mPath).exists()) { close(mFD); mFD = -1; }  // don't need fd if we can access by name
  }
  ~AndroidFile() override { if(mFD >= 0) close(mFD); mFD = -1; }
  std::string fsPath() const override { return mPath; }
  std::string sqliteURI() const override {
    return mFD >= 0 ? "file:///dev/fd/" + std::to_string(mFD) + "?vfs=fdvfs&immutable=1&mode=ro"
        : sqliteFileURI(mPath);
  }
  std::vector<char> readAll() const override {
    std::vector<char> buff;
    int fd = mFD >= 0 ? mFD : open(mPath.c_str(), O_RDONLY, 0);
    off_t n = lseek(fd, 0, SEEK_END);
    if(n < 0)
      LOGE("Error reading %s (fd %d)", mPath.c_str(), fd);
    else if(n > 0) {
      buff.resize(n, 0);
      lseek(fd, 0, SEEK_SET);
      read(fd, buff.data(), n);
    }
    if(mFD < 0 && fd >= 0)
      close(fd);
    return buff;
  }
};

JNI_FN(openFileDesc)(JNIEnv* env, jclass, jint request, jstring jfilename, jint jfd)
{
  // should match onActivityResult() request codes in MapsActivity.java
  enum { DROPPED = 0, ID_OPEN_DOCUMENT = 2, ID_READ_FOLDER = 3, ID_WRITE_FOLDER = 4 };

  char buff[256];
  int len = readlink(("/proc/self/fd/" + std::to_string(jfd)).c_str(), buff, 256);
  if(len > 0 && len < 256) {
    buff[len] = '\0';
    // This hack seems to require storage permission (API 29 app on Android 13); we'll see what happens with later API version!
    // another option: https://sqlite.org/forum/info/57aaaf20cf703d301fed5aeaef59e70723f1d9454fb3a4e6383b2bfac6897e5a
    // last resort is reading into a file in app's cache directory in Java
    std::string s(buff);
    size_t pos = s.find("/mnt/user/0/");
    if(pos != std::string::npos)
      s.replace(pos, sizeof("/mnt/user/0/") - 1, "/storage/");
    PLATFORM_LOG("readlink returned: %s (fd %d)\n", buff, jfd);
    if(request == ID_OPEN_DOCUMENT && openFileCallback) {
      platformRunOnAppThread([s, jfd, cb=std::move(openFileCallback)](){
        cb(std::make_unique<AndroidFile>(s, jfd));
      });
    }
    else if((request == ID_READ_FOLDER || request == ID_WRITE_FOLDER) && pickFolderCallback)
      platformRunOnAppThread([s, cb=std::move(pickFolderCallback)](){ cb(s.c_str()); });
    else if(request == DROPPED) {
      runOnApp([s, jfd](){ MapsApp::inst->onFileDropped(std::make_unique<AndroidFile>(s, jfd)); });
    }
  }
  openFileCallback = {};  // clear
  pickFolderCallback = {};
}
