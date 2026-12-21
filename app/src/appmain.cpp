// appMain() (shared by all platforms) and per-platform startup (initConfig(), appStarted()), platform event
//  handling and app thread tasks (MapsApp::sdlEvent(), runOnMainThread()), desktop (Linux, Windows, and macOS)
//  MapsApp hooks and file dialogs, and mobile save file dialog; platform layers are in ugui/platforms/, other
//  MapsApp hooks in app/<platform>/
#include "mapsapp.h"
#include "automation.h"
#include "util.h"
#include "gaml/src/yaml.h"
#include "ugui/svggui.h"
#include "ugui/svggui_platform.h"
#include "util/elevationManager.h"
#include "util/asyncWorker.h"
#include <thread>

#if PLATFORM_DESKTOP
#include "util/yamlPath.h"
#include "nfd.h"
#include "urlClient.h"
#include <climits>  // INT_MIN
#if PLATFORM_WIN
#include "windowsPlatform.h"
#elif PLATFORM_OSX
#include <unistd.h>  // symlink()
#include <sys/stat.h>  // lstat()
#include "osxPlatform.h"
#else
#include <unistd.h>  // symlink()
#include <sys/stat.h>  // lstat()
#include "linuxPlatform.h"
#endif
#endif

void MapsApp::runOnMainThread(std::function<void()> fn)
{
  if(std::this_thread::get_id() == mainThreadId)
    fn();
  // platform runs task from platformProcessEvents(), so it runs even if no frame is drawn (e.g. no surface on
  //  Android while recording track)
  else
    platformRunOnAppThread(std::move(fn));
}

#define SVGGUI_UTIL_IMPLEMENTATION
#include "ugui/svggui_util.h"  // sdlEventLog for debugging

void MapsApp::sdlEvent(SDL_Event* event)
{
  //LOGW("%s", sdlEventLog(event).c_str());
  // simulate touch input w/ mouse (for testing): mouse events sent as touch events, hover events discarded
  if(simulateTouch && (event->type == SDL_FINGERDOWN || event->type == SDL_FINGERUP
      || event->type == SDL_FINGERMOTION) && event->tfinger.touchId == SDL_TOUCH_MOUSEID) {
    if(event->type == SDL_FINGERMOTION && !event->tfinger.fingerId) { return; }  // fingerId = buttons for motion
    event->tfinger.touchId = 0;
  }
  if(std::this_thread::get_id() == mainThreadId)
    gui->sdlEvent(event);
  else
    runOnMainThread([_event = *event]() mutable { gui->sdlEvent(&_event); });
}

PlatformWindow* platformWin = NULL;  // used by automation.cpp

// Tangram platform requests render
void TANGRAM_WakeEventLoop() { PLATFORM_WakeEventLoop(); }

// app lifecycle events (mobile) are dispatched synchronously by platform (e.g., must stop drawing before
//  entering background)
static void appEventHandler(SDL_Event* event)
{
  if(event->type == SDL_APP_WILLENTERBACKGROUND) {
    if(MapsApp::inst) { MapsApp::inst->onSuspend(); }
  }
  else if(event->type == SDL_APP_DIDENTERFOREGROUND) {
    if(MapsApp::inst) { MapsApp::inst->onResume(); }
  }
  else if(event->type == SDL_APP_TERMINATING || event->type == SDL_QUIT)  // SDL_QUIT: desktop window closed
    MapsApp::runApplication = false;
  else if(event->type == SDL_DROPFILE) {  // desktop
    if(MapsApp::inst) { MapsApp::inst->onFileDropped(PlatformFile::fromPath(event->drop.file)); }
    free(event->drop.file);
  }
  else if(event->type < SDL_APP_TERMINATING || event->type > SDL_APP_DIDENTERFOREGROUND)
    MapsApp::sdlEvent(event);
}

#if PLATFORM_DESKTOP
// Desktop (Linux, Windows, and macOS): MapsApp hooks and file dialogs; command line, config, config folder
//  (Linux and macOS), and window position are handled in initConfig(), keyboard shortcuts in appStarted();
//  Windows location (Location API) is in app/windows/winapp.cpp, macOS location (Core Location) in
//  app/mac/macapp.mm

static std::string automationPath;

#if PLATFORM_LINUX || PLATFORM_OSX
// resources linked into config folder (and test folder, see automation.cpp); hardcoding resources to symlink is
//  obviously not ideal...
extern const std::vector<const char*> linkedResources =
    {"config.default.yaml", "mapsources.default.yaml", "plugins", "res", "scenes", "shared"};
#endif

// MapsApp platform hooks not used on desktop
void MapsApp::setServiceState(int state, float intervalSec, float minDist) {}
void MapsApp::updateServiceNotification(const char* text, int64_t startMs) {}
void MapsApp::extractAssets(const char*) {}
#if PLATFORM_LINUX
void MapsApp::setSensorsEnabled(int sensors) {}
#endif

// file dialogs

void MapsApp::openFileDialog(std::vector<FileDialogFilter_t> filters, PlatformFileFn_t callback)
{
  nfdchar_t* outPath;
  nfdresult_t result = NFD_OpenDialog(&outPath, (nfdfilteritem_t*)filters.data(), filters.size(), NULL);
  if(result == NFD_OKAY) {
    callback(PlatformFile::fromPath(outPath));
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_OpenDialog error: %s", NFD_GetError());
}

void MapsApp::pickFolderDialog(FilePathFn_t callback, bool readonly)
{
  nfdchar_t* outPath;
  nfdresult_t result = NFD_PickFolder(&outPath, NULL);
  if(result == NFD_OKAY) {
    callback(outPath);
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_PickFolder error: %s", NFD_GetError());
}

void MapsApp::saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback)
{
  ASSERT(!filters.empty() && "saveFileDialog requires filters!");  // filters required for Android, so test here
  nfdchar_t* outPath;
  if(!filters.empty())
    name.append(".").append(filters.back().spec);
  nfdresult_t result = NFD_SaveDialog(&outPath, (nfdfilteritem_t*)filters.data(), filters.size(), NULL, name.c_str());
  if(result == NFD_OKAY) {
    callback(outPath);
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_SaveDialog error: %s", NFD_GetError());
}
#endif  // PLATFORM_DESKTOP

#if PLATFORM_MOBILE
// mobile: save file dialog writes to temp folder, then exports; open file and pick folder dialogs in app/<platform>/
void MapsApp::saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback)
{
  if(filters.empty()) return;
  FSPath filePath(MapsApp::baseDir, "temp/" + name + "." + filters.front().spec);
  createPath(filePath.parentPath());
  callback(filePath.c_str());
  if(!filePath.exists()) return;
  exportFile(filePath.c_str(), filters.front().name, name.c_str());
}
#endif

#if PLATFORM_IOS
namespace Tangram {
Platform* createiOSPlatform();  // iosPlatform.h is an Objective-C header
}
extern "C" void iosPlatform_excludeFromBackup(const char* url);  // app/ios/ioshelper.mm
#elif PLATFORM_ANDROID
extern "C" int sqlite3_fdvfs_init(const char* vfsName, int makeDflt, const char* osVfs);  // sqlite_fdvfs.h
#endif

// before platformInit(): set up base folder, load config, and create Tangram platform (MapsApp::platform); may
//  set window position and GL swap interval in cfg
static bool initConfig(int argc, char* argv[], PlatformConfig& cfg)
{
#if PLATFORM_DESKTOP
#if PLATFORM_WIN
  // log to parent console, if any (printing to old console is slow, but Powershell is fine)
  winLogToConsole = attachParentConsole();
  Tangram::WindowsPlatform::logToConsole = winLogToConsole;
#endif
  // --automation <path> (UI automation, see automation.cpp; implies test mode), --test-dir <dir> (folder for
  //  test mode, not cleared, instead of default folder) and --test-cache <dir>|none (shared tile cache for test
  //  mode) must be handled before config is loaded
  std::string testDir, testCache;
  std::vector<const char*> args;
  for(int argi = 1; argi < argc; ++argi) {
    if(argi + 1 < argc && strcmp(argv[argi], "--automation") == 0) { automationPath = argv[++argi]; }
    else if(argi + 1 < argc && strcmp(argv[argi], "--test-dir") == 0) { testDir = argv[++argi]; }
    else if(argi + 1 < argc && strcmp(argv[argi], "--test-cache") == 0) { testCache = argv[++argi]; }
    else { args.push_back(argv[argi]); }
  }
  if(!automationPath.empty() && !MapsApp::devHooks) {
    PLATFORM_LOG("UI automation not included in this build\n");
    automationPath.clear();
  }
  // base folder w/ resources: working dir, else exe folder, else ../../assets/ relative to exe folder (macOS:
  //  else ../Resources/ relative to exe folder, i.e., app bundle Contents/Resources/)
  MapsApp::baseDir = canonicalPath("./");
  if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists()) {
    std::string exeDir = argc > 0 ? canonicalPath(FSPath(argv[0]).parentPath()) : MapsApp::baseDir;
    MapsApp::baseDir = exeDir;
#if PLATFORM_OSX
    if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists())
      MapsApp::baseDir = canonicalPath(FSPath(exeDir, "../Resources/"));
#endif
    if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists())
      MapsApp::baseDir = canonicalPath(FSPath(exeDir, "../../assets/"));
  }
  // test mode (w/ --automation): private test folder as base folder (automation.cpp)
  if(!automationPath.empty() && !MapsApp::devHooks->initTestDir(testDir, testCache)) { return false; }
#if PLATFORM_LINUX || PLATFORM_OSX
  // config folder w/ links to resources, unless test mode or config.yaml exists in base folder: Linux:
  //  $XDG_CONFIG_HOME/Ascend/ (default ~/.config/Ascend/); macOS: ~/Library/Application Support/Ascend/ (app
  //  bundle is read-only)
  if(automationPath.empty() && !FSPath(MapsApp::baseDir, "config.yaml").exists()) {
    const char* home = getenv("HOME");
#if PLATFORM_OSX
    FSPath cfgdir(home && home[0] ? FSPath(home, "Library/Application Support/Ascend/").path : "");
#else
    const char* xdgcfg = getenv("XDG_CONFIG_HOME");
    FSPath cfgdir(xdgcfg && xdgcfg[0] == '/' ? FSPath(xdgcfg, "Ascend/").path :  // must be absolute per spec
        home && home[0] ? FSPath(home, ".config/Ascend/").path : "");
#endif
    bool ok = !cfgdir.isEmpty() && createPath(cfgdir);
    if(ok && !cfgdir.child("config.default.yaml").exists()) {
      FSPath base(MapsApp::baseDir);
      for(const char* l : linkedResources) {
        // replace dangling link (e.g. app was moved)
        struct stat st;
        if(lstat(cfgdir.child(l).c_str(), &st) == 0 && S_ISLNK(st.st_mode)) { unlink(cfgdir.child(l).c_str()); }
        if(symlink(base.child(l).c_str(), cfgdir.child(l).c_str()) != 0) { ok = false; break; }  // abort on error
      }
    }
    if(ok) { MapsApp::baseDir = cfgdir.path; }
  }
#endif
  MapsApp::loadConfig("");

  // command line args: --<config path> <value>, e.g. --view.zoom 12; values starting w/ [ or { are parsed as
  //  YAML flow collections, e.g. --ui.position "[0, 0, 800, 900]"
  for(size_t argi = 0; argi + 1 < args.size(); argi += 2) {
    YAML::Node* node = NULL;
    if(strncmp(args[argi], "--", 2) == 0 &&
        (node = Tangram::YamlPath(std::string("+") + (args[argi] + 2)).get(MapsApp::config))) {
      const char* val = args[argi+1];
      if(val[0] == '[' || val[0] == '{') { *node = YAML::parse(val); }
      else { *node = val; }
    }
    else
      LOGE("Unknown command line argument: %s", args[argi]);
  }

  // window position: [x, y, width, height, maximized, display], x, y relative to display; display defaults to
  //  primary (e.g. for old [x, y, width, height] setting); platform resets position if it doesn't fit display;
  //  old Windows setting [left, top, right, bottom, maximized] (outer window rect) is ignored
  const YAML::Node& posYaml = MapsApp::cfg()["ui"]["position"];
  if(posYaml.size() == 4 || posYaml.size() >= 6) {
    cfg.pos.x = posYaml[0].as<int>(0);
    cfg.pos.y = posYaml[1].as<int>(0);
    cfg.pos.w = posYaml[2].as<int>(0);
    cfg.pos.h = posYaml[3].as<int>(0);
  }
  if(posYaml.size() >= 6) {
    cfg.pos.maximized = posYaml[4].as<int>(0);
    cfg.pos.display = posYaml[5].as<int>(-1);
  }
  // gl_swap_interval (for debugging): 0 to not set swap interval (driver default); default is adaptive vsync
  //  if available
  int swapint = MapsApp::cfg()["gl_swap_interval"].as<int>(INT_MIN);
  if(swapint) { cfg.flags |= PlatformConfig::GL_VSYNC; }
  cfg.swapInterval = swapint == INT_MIN ? 0 : swapint;

  // file dialog setup
  if(NFD_Init() != NFD_OKAY)
    LOGE("NFD_Init error: %s", NFD_GetError());
  Tangram::UrlClient::Options urlOptions;
  urlOptions.maxHttpVersion = MapsApp::cfg()["storage"]["http_version"].as<uint32_t>(urlOptions.maxHttpVersion);
#if PLATFORM_WIN
  MapsApp::platform = new Tangram::WindowsPlatform(urlOptions);
#elif PLATFORM_OSX
  MapsApp::platform = new Tangram::OSXPlatform(urlOptions);
#else
  MapsApp::platform = new Tangram::LinuxPlatform(urlOptions);
#endif
#elif PLATFORM_IOS
  // documents folder for config, cache, etc.; platform sets working dir to app bundle
  MapsApp::baseDir = FSPath(getenv("HOME"), "Documents/").path;
  MapsApp::loadConfig(FSPath(canonicalPath("./"), "assets/").c_str());
  MapsApp::platform = Tangram::createiOSPlatform();
#elif PLATFORM_ANDROID
  // MapsApp::baseDir, config, and MapsApp::platform are set up by MapsLib.init() (androidApp.cpp), which runs
  //  before app thread is started
  sqlite3_fdvfs_init("fdvfs", 0, NULL);
#endif
  return true;
}

// after MapsApp and GUI are created
static void appStarted(MapsApp* app)
{
#if PLATFORM_DESKTOP
  if(!automationPath.empty()) { MapsApp::devHooks->startAutomation(automationPath); }
#elif PLATFORM_IOS
  // docs say ~/Library/Caches can be cleared by iOS, so tiles should not be stored there!
  iosPlatform_excludeFromBackup("cache");
  iosPlatform_excludeFromBackup("fts1.sqlite");
#elif PLATFORM_ANDROID
  if(MapsApp::prevVersion == 0) {
    MapsApp::messageBox("Choose folder", "To use an external data folder, enable All Files Access for Ascend"
        " in Android settings, then choose OK to select a folder.", {"OK", "Cancel"},
        [=](std::string res){
          if(res != "OK") { return; }
          MapsApp::pickFolderDialog([app](const char* path){
            PLATFORM_LOG("Selected data folder: %s\n", path);
            if(!FSPath(path, ".nomedia").exists("wb")) {
              MapsApp::messageBox("Error", "Unable to write to selected folder - All Files Access not enabled?", {"OK"});
              MapsApp::config["prev_version"] = 0;  // try again when reopened
              return;
            }
            MapsApp::config["base_directory"] = path;
            app->saveConfig();
            MapsApp::messageBox("Reopen", "Please reopen the application to use new data folder.", {"OK"});
                //[](std::string){ runApplication = false; });  -- just freezes app w/o exiting
          });
        });
  }
#endif
}

int appMain(int argc, char* argv[])
{
  // no historical touch points, as before (not tested w/ gestures), except Windows pen history (always used)
  int flags = PlatformConfig::USE_GL | PlatformConfig::GL_SHARED_CTX
      | (PLATFORM_WIN ? 0 : PlatformConfig::NO_TOUCH_HISTORY);
  PlatformConfig platformCfg = {"Ascend Maps", "Ascend", {0, 0, 0, 0, 0, -1}, flags, 0, 0};
  if(!initConfig(argc, argv, platformCfg)) { return -1; }
#ifdef MAPS_TANGRAM_FBO
  platformCfg.msaa = 0;
#else
  platformCfg.msaa = MapsApp::cfg()["tangram"]["msaa_samples"].as<int>(4);
#endif
  platformWin = platformInit(platformCfg);
  if(!platformWin || !(platformCfg.flags & PlatformConfig::USE_GL)) {
    // Tangram requires OpenGL; platform falls back to SW rendering if GL setup fails
    platformMessageBox("Error", "Unable to create OpenGL window.");
    if(platformWin) { platformShutdown(); }
    return -1;
  }
  // DPI (nominal on desktop, see SDL_GetDisplayDPI() in ugui platform layers)
  float dpi = 0;
  if(SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(platformWin), &dpi, NULL, NULL) != 0 || dpi <= 0)
    dpi = 160;

  // offscreen worker for 3D terrain
  if(platformCfg.flags & PlatformConfig::GL_SHARED_CTX) {
    auto offscreenWorker = std::make_unique<Tangram::AsyncWorker>("Ascend offscreen GL worker");
    offscreenWorker->enqueue([](){ platformMakeSharedGLContextCurrent(true); });
    Tangram::ElevationManager::offscreenWorker = std::move(offscreenWorker);
  }
  else
    LOGE("Unable to create shared GL context for offscreen worker");

  // MapsApp setup
  MapsApp* app = new MapsApp();
  app->start(platformWin, dpi);
  platformSetEventHandler(appEventHandler);
  appStarted(app);

  // main loop
  // continuous rendering (animated styles): mapUpdate() requests render, which wakes event loop
  while(MapsApp::runApplication && platformProcessEvents(true)) {
    int fbWidth = 0, fbHeight = 0;
    SDL_GetWindowSize(platformWin, &fbWidth, &fbHeight);
    bool skipSwap = MapsApp::noDraw && !MapsApp::drawNextFrame;  // drawFrame() clears drawNextFrame
    // no surface on Android while app is in background, but app keeps running (e.g. for track recording)
    bool frameDrawn = fbWidth > 0 && fbHeight > 0 && app->drawFrame(fbWidth, fbHeight);
    // after drawFrame() so view complete check sees new map state, and before swap so screenshot can read the
    //  new frame from back buffer
    if(MapsApp::devHooks)
      MapsApp::devHooks->poll(frameDrawn);
    if(frameDrawn && !skipSwap)
      platformPresent();
  }
  if(MapsApp::devHooks)
    MapsApp::devHooks->shutdown();

#if PLATFORM_DESKTOP
  // save window position
  WindowPos pos = platformGetWindowPos();
  app->config["ui"]["position"] = YAML::Array({pos.x, pos.y, pos.w, pos.h, pos.maximized, pos.display});
#endif
  app->onSuspend();
  platformSetEventHandler(NULL);
  delete app;

  auto offscreenWorker = std::move(Tangram::ElevationManager::offscreenWorker);
  if(offscreenWorker) {
    offscreenWorker->enqueue([](){
      Tangram::ElevationManager::shutdown();
      platformMakeSharedGLContextCurrent(false);
    });
    offscreenWorker->waitForCompletion();
    offscreenWorker.reset();  // wait for thread exit
  }
  platformShutdown();
#if PLATFORM_DESKTOP
  NFD_Quit();
#endif
  return 0;
}
