#pragma once

#include <string>

union SDL_Event;

// Dev/testing features implemented by automation.cpp, which is only linked into Linux desktop dev builds;
//  MapsApp::devHooks is NULL otherwise
class DevHooks
{
public:
  virtual ~DevHooks() {}
  // test mode (w/ --automation): private test folder w/ links to resources is set as base folder; default test
  //  folder (testDir empty) is cleared at startup; cache folder links to shared test cache (testCache, default
  //  ~/.cache/ascend-test/, "none" for no link); false on error (e.g. another test instance running)
  virtual bool initTestDir(const std::string& testDir, const std::string& testCache) = 0;
  // start UI automation reading commands from path (FIFO, or "-" for stdin)
  virtual bool startAutomation(const std::string& path) = 0;
  // call after each iteration of main loop
  virtual void poll(bool frameDrawn) = 0;
  // testing/debugging keyboard shortcuts (SDL_KEYDOWN event): PrintScreen: layout SVG (debug_layout.svg, see
  //  UiDriver::saveLayoutSvg()), Shift+PrintScreen: screenshot, Ctrl+PrintScreen: toggle SvgGui::debugDirty,
  //  Ctrl+Shift+PrintScreen: simulate keyboard hidden, Ctrl+Shift+F5: malloc_trim(); true if handled
  virtual bool onKey(SDL_Event* event) = 0;
  // "Step tile loading": hold tiles that become ready; show next held tile (false if not holding)
  virtual void holdTiles(bool hold) = 0;
  virtual bool releaseTile() = 0;
  // call after main loop exits, before platform shutdown: automation threads stop using the platform
  virtual void shutdown() = 0;
};
