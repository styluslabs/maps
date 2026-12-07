// Linux: MapsApp platform hooks and config folder setup; platform layer is ugui/platforms/linuxmain.cpp, appMain()
//  and desktop (Linux and Windows) parts are in mapsapp.cpp, and test folder setup and screenshots (dev builds) in
//  automation.cpp
#include <unistd.h>  // symlink()
#include "mapsapp.h"
#include "ugui/svggui_platform.h"
#include "util.h"
#include "log.h"

void MapsApp::setSensorsEnabled(int sensors) {}

// resources linked into config folder (and test folder, see automation.cpp); hardcoding resources to symlink is
//  obviously not ideal...
extern const std::vector<const char*> linkedResources =
    {"config.default.yaml", "mapsources.default.yaml", "plugins", "res", "scenes", "shared"};

void desktopInit(bool testMode)
{
  if(testMode) { return; }  // base folder is test folder (automation.cpp)

  // if config.yaml already exists in base dir, use that
  if(FSPath(MapsApp::baseDir, "config.yaml").exists()) { return; }

  // use $HOME/.config/ascend
  const char* env_home = getenv("HOME");
  if(!env_home || !env_home[0]) { return; }
  FSPath xdgcfg(env_home, ".config/Ascend/");
  if(!createPath(xdgcfg)) { return; }
  if(!xdgcfg.child("config.default.yaml").exists()) {
    FSPath base(MapsApp::baseDir);
    for(const char* l : linkedResources) {
      if(symlink(base.child(l).c_str(), xdgcfg.child(l).c_str()) != 0) { return; }  // abort on error
    }
  }
  MapsApp::baseDir = xdgcfg.path;
}
