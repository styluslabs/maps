#pragma once

#include <string>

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
  // save next frame as PNG (requests a frame)
  virtual void screenshotNextFrame(const std::string& path) = 0;
  // save top window's SVG after next layout, w/ layout:ltwh attributes (full layout w/ SvgGui::debugLayout; see
  //  UiDriver::saveLayoutSvg())
  virtual void layoutSvgNextFrame(const std::string& path) = 0;
  // "Step tile loading": hold tiles that become ready; show next held tile (false if not holding)
  virtual void holdTiles(bool hold) = 0;
  virtual bool releaseTile() = 0;
  // call after main loop exits, before platform shutdown: automation threads stop using the platform
  virtual void shutdown() = 0;
};
