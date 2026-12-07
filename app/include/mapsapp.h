#pragma once

#include <cmath>  // for NAN
#include "mapscomponent.h"
#include "gpxfile.h"
#include "ulib/threadutil.h"

class TouchHandler;
class MapsTracks;
class MapsBookmarks;
class MapsOffline;
class MapsSources;
class MapsSearch;
class PluginManager;
class MapsGui;
class SQLiteDB;

class SvgGui;
class TextLabel;
class Splitter;
class Pager;
class Window;
class Menubar;
class SharedMenu;
class MapsWidget;
class ScaleBarWidget;
class CrosshairWidget;
class ProgressCircleWidget;
class ManageColorsDialog;
class Color;
class Painter;
class Point;
struct Rect;
struct sqlite3;
struct SDL_Window;
struct Timer;
union SDL_Event;
struct NVGLUframebuffer;
struct NVGSWUblitter;

namespace YAML { class Node; }

class PlatformFile
{
public:
  PlatformFile() {}
  PlatformFile(const PlatformFile& other) = delete;
  virtual ~PlatformFile() {}
  virtual std::string sqliteURI() const = 0;
  virtual std::string fsPath() const = 0;
  virtual std::vector<char> readAll() const = 0;
  // build SQLite URI for local file path (escapes special chars, handles Windows paths); result is safe to
  //  use inside single-quoted SQL string literal
  static std::string sqliteFileURI(std::string path, const char* params = "mode=ro");
  // file w/ local file system path (desktop file dialogs, dropped files)
  static std::unique_ptr<PlatformFile> fromPath(const std::string& path);
};

// file w/ local file system path
class PathFile : public PlatformFile
{
public:
  std::string mPath;
  PathFile(std::string _path) : mPath(_path) {}
  std::string fsPath() const override { return mPath; }
  std::string sqliteURI() const override { return sqliteFileURI(mPath); }
  std::vector<char> readAll() const override;
};

class MapsApp
{
public:
  MapsApp(Platform* _platform);
  ~MapsApp();  // impl must be outside header to allow unique_ptr members w/ incomplete types

  void mapUpdate(double time);
  void onMouseWheel(double x, double y, double scrollx, double scrolly, bool rotating, bool shoving);
  //void onResize(int wWidth, int wHeight, int fWidth, int fHeight);
  void onSuspend();
  void onResume();
  void onLowMemory(bool critical);
  void onLowPower(int state);
  void updateLocation(const Location& _loc);
  void updateOrientation(double time, float azimuth, float pitch, float roll);
  void updateGpsStatus(int satsVisible, int satsUsed);

  void tapEvent(float x, float y);
  void doubleTapEvent(float x, float y);
  void longPressEvent(float x, float y);
  void hoverEvent(float x, float y);
  void fingerEvent(int action, float x, float y);

  void loadSceneFile(bool async = true, bool setPosition = false);
  void setTerrain3D(bool enable);
  bool needsRender() const { return map->getPlatform().isContinuousRendering(); }
  void getMapBounds(LngLat& lngLatMin, LngLat& lngLatMax);
  Rect getMapViewport();
  Point lngLatToScreenPoint(LngLat lngLat);
  LngLat getMapCenter();
  double getElevation(LngLat pos, std::function<void(double)> callback = {}, bool forcecall = false);
  typedef std::function<void(int)> PickResultStepper;
  void setPickResult(LngLat pos, std::string namestr, const std::string& propstr, PickResultStepper = {});
  const YAML::Node& sceneConfig();
  std::string getPlaceTitle(const Properties& props) const;
  void gotoCameraPos(const CameraPosition& campos);
  void lookAt(LngLat a, LngLat b, float maxZoom = 16, float rotation = 0, float tilt = 0);
  std::shared_ptr<TileSource> getElevationSource();
  void toggleFollow();
  void onFileDropped(std::unique_ptr<PlatformFile> file);

  Location currLocation = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  float orientation = 0;
  float locMarkerAngle = 0;
  CameraPosition prevCamPos;
  enum { NO_FOLLOW = 0, FOLLOW_PENDING, FOLLOW_POS, FOLLOW_ORIENT } followState = NO_FOLLOW;
  double orientationTime = 0;

  MarkerID pickResultMarker = 0;
  MarkerID pickedMarkerId = 0;
  MarkerID locMarker = 0;
  Tangram::MapState mapState;
  std::string pickResultName;
  std::string pickResultProps;
  std::string pickResultOsmId;
  LngLat pickResultCoord = {NAN, NAN};
  PickResultStepper pickResultStepper;
  LngLat tapLocation = {NAN, NAN};
  bool tapIsLongPress = false;
  bool searchActive = false;
  //int gpsSatsUsed = 0;
  bool currLocPlaceInfo = false;  // special case of showing place info for current location
  bool hasLocation = false;
  bool glNeedsInit = true;
  bool drawOnMap = false;
  bool appSuspended = false;
  int64_t historyMaxAge = 0;

  std::vector<SceneUpdate> sceneUpdates;
  std::string sceneFile;
  std::string sceneYaml;

  // members constructed in declaration order, destroyed in reverse order, so Map will be destroyed last
  std::unique_ptr<Map> map;
  std::unique_ptr<Painter> painter;
  std::unique_ptr<Window> win;
  std::unique_ptr<MapsGui> ui;  // after win so destroyed before it

  std::shared_ptr<ClientDataSource> tracksDataSource;
  std::unique_ptr<TouchHandler> touchHandler;
  std::unique_ptr<MapsTracks> mapsTracks;
  std::unique_ptr<MapsBookmarks> mapsBookmarks;
  std::unique_ptr<MapsOffline> mapsOffline;
  std::unique_ptr<MapsSources> mapsSources;
  std::unique_ptr<MapsSearch> mapsSearch;
  std::unique_ptr<PluginManager> pluginManager;

  void createGUI(SDL_Window* sdlWin);
  bool drawFrame(int fbWidth, int fbHeight);
  void setDpi(float dpi);
  // actions (from GUI)
  void recenter();
  void reorient();
  void toggleSensors();
  void setMetricUnits(bool metric);
  void showPlaceBorder(const std::string& osmId, bool persist);
  void debugSetLocation();
  void dumpJSStats(bool print = true);
  void clearPickResult();
  void saveConfig();

  static SvgNode* uiIcon(const char* id);
  static void runOnMainThread(std::function<void()> fn);
  // for platform callbacks (other threads, or UIKit/COM callbacks inside platformProcessEvents()): run fn on app
  //  thread after current events are processed; before MapsApp exists, fn is queued to run w/ first frame
  static void queueFromPlatform(std::function<void()> fn);
  static void messageBox(std::string title, std::string message,
      std::vector<std::string> buttons = {"OK"}, std::function<void(std::string)> callback = {});
  typedef std::function<void(std::unique_ptr<PlatformFile>)> PlatformFileFn_t;
  struct FileDialogFilter_t { const char* name; const char* spec; };
  static void openFileDialog(std::vector<FileDialogFilter_t> filters, PlatformFileFn_t callback);
  typedef std::function<void(const char*)> FilePathFn_t;
  static void pickFolderDialog(FilePathFn_t callback, bool readonly = true);
  // mobile: callback writes file to temp folder, which is then shared/exported w/ exportFile()
  static void saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback);
  static void exportFile(const char* path, const char* mimeType, const char* title);  // Android, iOS
  // sensors: 0 to disable, else SENSOR_LOCATION (GPS, orientation) | SENSOR_BARO
  enum { SENSOR_LOCATION = 1, SENSOR_BARO = 2 };
  static void setSensorsEnabled(int sensors);
  int sensorFlags() const;
  // state: 0 to stop, else SERVICE_RECORD | sensors to use while recording (SERVICE_BARO, SERVICE_STEPS)
  enum { SERVICE_RECORD = 1, SERVICE_BARO = 2, SERVICE_STEPS = 4 };
  static void setServiceState(int state, float intervalSec = 0, float minDist = 0);
  // text and chronometer start time (ms since epoch) for track recording notification (Android only)
  static void updateServiceNotification(const char* text, int64_t startMs);
  static void extractAssets(const char* assetPath);
  static bool loadConfig(const char* assetPath);
  static void sdlEvent(SDL_Event* event);
  static const YAML::Node& cfg() { return config; }  // for use when reading config

  static std::string elevToStr(double meters);
  static std::string distKmToStr(double dist, int prec = 2, int sigdig = 100);
  static std::string speedToStr(double metersPerSec);

  static MapsApp* inst;
  static Platform* platform;
  static std::string baseDir;
  static SvgGui* gui;
  static YAML::Node config;
  static std::string configFile;
  static SQLiteDB placesDB;
  static sqlite3* bkmkDB;
  static bool metricUnits;
  static bool terrain3D;
  static std::vector<Color> markerColors;
  static ThreadSafeQueue< std::function<void()> > taskQueue;
  static std::thread::id mainThreadId;
  static bool runApplication;
  // UI automation hooks, set by automation.cpp (only linked into desktop dev builds); NULL otherwise
  static bool (*startAutomationFn)(const std::string& path);
  static void (*automationPoll)(bool frameDrawn);  // call after each iteration of main loop
  // test mode (w/ --automation): private test folder (temp folder, deleted on exit, if testDir is empty) w/ links
  //  to resources is set as base folder; false on error
  static bool (*initTestDirFn)(const std::string& testDir);
  // save frame (or region w/ top left x, y; w <= 0 for whole window) as PNG from back buffer (before swap) or
  //  front buffer (after swap)
  static bool (*screenshotFn)(const char* path, int x, int y, int w, int h, bool front);
  // automation: frames update map (incl. 3D terrain depth pass) and UI but draw nothing to the screen (no map
  //  render, no blits, no buffer swap), except a frame requested w/ drawNextFrame (e.g. for a screenshot); note
  //  that map selection (picking) is done by map render
  static bool noDraw;
  static bool drawNextFrame;
  static bool simulateTouch;
  static bool lowPowerMode;
  static int prevVersion;
  static int versionCode;
  static std::string versionStr;

private:
  void sendMapEvent(MapEvent_t event);
  void updateLocMarker();

  // needs to be deleted before Map because texture deletion uses RenderState
  // - weak_ptr<Texture> doesn't work when we load texture ourselves
  std::unique_ptr<Tangram::Raster> cachedElevTex;

  bool flyToPickResult = false;
  bool flyingToCurrLoc = false;
  bool initToCurrLoc = false;
  bool sensorsEnabled = PLATFORM_MOBILE;
  bool locMarkerNeedsUpdate = true;
  bool persistBounds = false;
  int shuffleSeed = 0;

  int mapsFBFlags = 0;
  int nvglFBFlags = 0;
  NVGLUframebuffer* mapsFB = NULL;
  NVGLUframebuffer* nvglFB = NULL;
  NVGSWUblitter* nvglBlit = NULL;
};

// platform specific parts of appMain(), in app/<platform>/ (Linux and Windows: in mapsapp.cpp)
struct PlatformConfig;
// before platformInit(): set up base folder and load config; may set window position and GL swap interval in cfg
bool appInitConfig(int argc, char* argv[], PlatformConfig& cfg);
// after platformInit(): load GL functions if needed (Windows), create Tangram platform, get display DPI; NULL on error
Platform* appCreatePlatform(SDL_Window* win, float* dpi);
void appStarted(MapsApp* app);  // after MapsApp and GUI are created
void appFrameDone(MapsApp* app, bool frameDrawn);  // after each iteration of main loop
