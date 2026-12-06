#pragma once

#include "gpxfile.h"
#include "ugui/widgets.h"
#include "isect2d.h"
#include "util/glm.h"

class MapsApp;
class MapsGui;

// waypoints tab of track panel: waypoint list, route edit toolbar, routing, dragging waypoints on map, and
//  undo/redo of waypoint edits
class RouteEditor : public Widget
{
public:
  RouteEditor(MapsApp* _app);
  void setTrack(GpxFile* track);  // new active track (or NULL): resets waypoint editing state
  void trackMoved(GpxFile* track) { activeTrack = track; }  // same track at new address (e.g. route saved)
  void populate();  // rebuild waypoint list if needed; only call if waypoints tab is shown
  void updateMarkers(GpxFile* track);  // create/update waypoint and route step markers

  Waypoint* addWaypoint(Waypoint wpt);
  void editWaypoint(GpxFile* track, const Waypoint& wpt, std::function<void()> callback);
  bool findPickedWaypoint(GpxFile* track);  // show place info if app->pickedMarkerId is waypoint of track
  void insertWayptAndDrag(LngLat pos);  // long press on route
  void addPlaceActions(Toolbar* tb, const Waypoint& hoverLoc);  // place info actions for active track
  void toggleRouteEdit(bool show);
  void setAutoInsert(bool autoinsert);
  void resetHistory();

  // routing
  void addRoute(std::vector<Waypoint>&& route);
  void addRouteStep(const char* instr, int rteptidx, const char* turn, const char* street);
  void routePluginError(const char* err);

  // events
  bool onPickResult();  // adds waypoint and returns true if pick result is for us
  bool tapEvent(LngLat location);
  void fingerEvent(int action, LngLat pos);
  bool dragAutoPan(double dt);
  void onMapChange();
  void onMarkerLongPress();

  std::function<void(GpxFile*)> onRouteChanged;  // route points changed: update stats, plot, and track marker
  std::function<void(GpxFile*)> onWaypointsChanged;  // waypoints added or removed
  std::function<void(GpxFile*)> onShowTrack;  // show (and refresh) track panel for track
  std::function<void()> onSaveRoute;

  // for track panel toolbar and overflow menu
  Widget* toolbarRow = NULL;
  Button* saveRouteBtn = NULL;
  Button* showAllWptsItem = NULL;
  const GpxFile* navRoute = NULL;  // waypoints are named in measure mode (navRoute w/ direct routing)

private:
  void setRouteMode(const std::string& mode);
  void addWaypointItem(Waypoint& wp, const std::string& nextuid = {});
  void setPlaceInfoSection(GpxFile* track, const Waypoint& wpt);
  void createRoute(GpxFile* track);
  void removeWaypoint(GpxFile* track, const std::string& uid);
  Waypoint* nearestRoutePt(const Waypoint& wpt);
  void updateDistances();
  void hideDirectRoutePreview();
  // undo/redo for waypoint edits: history of active track's waypoint lists, saved after each edit
  void saveHistory(bool replaceLast = false);
  void restoreHistory(size_t pos);
  void updateUndoBtns();
  void startWayptDrag(Waypoint* wp);
  void updateWayptDrag();
  glm::vec2 dragEdgeVel(glm::vec2 p);

  MapsApp* app;
  MapsGui* ui;
  GpxFile* activeTrack = NULL;

  DragDropList* wayptContent = NULL;
  Widget* routeEditTb = NULL;  // AutoAdjContainer w/ route edit toolbar
  Button* routeModeBtn = NULL;
  Button* routePluginBtn = NULL;
  Widget* previewDistText = NULL;
  Button* retryBtn = NULL;
  Button* routeEditBtn = NULL;
  Button* insertWayptBtn = NULL;
  Button* undoBtn = NULL;
  Button* redoBtn = NULL;
  std::unique_ptr<Dialog> editWayptDialog;

  int pluginFn = 0;
  std::string insertionWpt;
  bool directRoutePreview = false;
  bool waypointsDirty = true;
  bool showAllWaypts = false;
  bool tapToAddWaypt = false;
  bool autoInsertWaypt = false;
  bool replaceWaypt = false;  // replacing waypt from search or bookmarks
  bool stealPickResult = false;  // adding waypt from search or bookmarks

  isect2d::ISect2D<glm::vec2> routeCollider;
  glm::dvec2 routeOrigin;
  Waypoint* dragWaypt = NULL;
  bool dragInserted = false;  // dragWaypt was just inserted (long press on route), so drag is same undo step
  glm::vec2 dragOffset;  // marker screen pos - finger pos at drag start
  LngLat dragPos;  // current position of dragged marker
  bool dragPanArmed = false;  // finger has been outside edge zone, so auto-pan is allowed
  std::vector<std::vector<Waypoint>> wayptHistory;  // [histPos] is current state; empty if no active track
  size_t histPos = 0;
};
