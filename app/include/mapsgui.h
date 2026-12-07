#pragma once

#include "mapscomponent.h"

class Window;
class TextLabel;
class Splitter;
class Pager;
class Menubar;
class SharedMenu;
class MapsWidget;
class ScaleBarWidget;
class CrosshairWidget;
class ProgressCircleWidget;
class ManageColorsDialog;
class SvgGui;
class Point;
struct Rect;
struct Timer;
struct SDL_Window;
union SDL_Event;
namespace YAML { class Node; }

// Main window layout and panel stack, place info panel, and floating map controls; app logic (button actions,
//  pick result state, etc.) is in MapsApp
class MapsGui
{
public:
  MapsGui(MapsApp* _app);
  ~MapsGui();  // impl must be outside header to allow unique_ptr members w/ incomplete types

  void createGUI(SDL_Window* sdlWin);  // creates MapsApp::win; components' panels created here
  void setWindowLayout(int fbWidth, int fbHeight);
  Rect getMapViewport() const;

  // panels
  void showPanel(Widget* panel, bool isSubPanel = false);
  bool popPanel();
  void maximizePanel(bool maximize);
  void showPanelContainer(bool show);
  bool isPanelVisible() const;
  Widget* topPanel() const { return panelHistory.empty() ? NULL : panelHistory.back(); }
  Rect panelBounds() const;
  int splitSize() const;
  int getPanelWidth() const;
  Toolbar* createPanelHeader(const SvgNode* icon, const char* title);
  Button* createPanelButton(const SvgNode* icon, const char* title, Widget* panel, bool menuitem = false);
  Widget* createMapPanel(Toolbar* header, Widget* content, Widget* fixedContent = NULL, bool canMinimize = true);
  Button* addUndeleteItem(const std::string& title, const SvgNode* icon, std::function<void()> callback);

  // place info panel
  void showPlaceInfo(LngLat pos, const std::string& namestr, const std::string& placetype, const YAML::Node& json);
  void addPlaceInfo(const char* icon, const char* title, const char* value);
  void placeInfoPluginError(const char* err);
  void updateLocPlaceInfo();

  // map controls
  void onMapUpdate(const CameraPosition& cpos, float progress);
  void setAttribution(const std::string& credits);
  void hideAttribution();
  void redrawScaleBar();
  void setGpsStatus(int satsVisible, int satsUsed);
  void setSensorsEnabled(bool enabled);
  void setFollow(bool follow);
  void setTerrain3DChecked(bool checked);

  enum EventTypes { PANEL_CLOSED=0xE001, PANEL_OPENED };

  MapsApp* app;
  SvgGui* gui;  // MapsApp::gui
  Window* win = NULL;  // MapsApp::win

  Widget* currLayout = NULL;
  Splitter* panelSplitter = NULL;
  Widget* panelSeparator = NULL;
  Widget* panelContainer = NULL;
  Widget* panelContent = NULL;
  Widget* mainTbContainer = NULL;
  Widget* bottomPadding = NULL;
  Widget* infoPanel = NULL;
  Widget* infoContent = NULL;
  Menubar* mainToolbar = NULL;
  Widget* mapsContent = NULL;
  MapsWidget* mapsWidget = NULL;
  Button* reorientBtn = NULL;
  Button* recenterBtn = NULL;
  Button* enableGPSBtn = NULL;
  Widget* gpsStatusBtn = NULL;
  CrosshairWidget* crossHair = NULL;
  Widget* legendContainer = NULL;
  ScaleBarWidget* scaleBar = NULL;
  SharedMenu* colorPickerMenu = NULL;
  std::vector<Widget*> panelHistory;
  std::vector<Widget*> panelPages;
  std::unique_ptr<ManageColorsDialog> customColorDialog;
  Widget* panelToSkip = NULL;
  Menu* undeleteMenu = NULL;
  Pager* panelPager = NULL;
  Button* terrain3dCb = NULL;
  Button* followGPSBtn = NULL;
  ProgressCircleWidget* progressWidget = NULL;
  std::function<bool(SvgGui*, Widget*, SDL_Event*)> pagerEventFilter;
  TextLabel* attribText = NULL;
  Timer* progressTimer = NULL;
  float currProgress = 1;
  float topInset = 0, bottomInset = 0;
  int placeInfoProviderIdx = 0;
  bool panelMaximized = false;
  bool panelMinimized = false;

private:
  void populateColorPickerMenu();
  void addDebugMenus(Menu* overflowMenu);
};
