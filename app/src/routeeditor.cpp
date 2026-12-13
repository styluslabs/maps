#include "routeeditor.h"
#include "mapsapp.h"
#include "mapsgui.h"
#include "util.h"
#include "mapwidgets.h"
#include "plugins.h"
#include "mapsearch.h"
#include "bookmarks.h"
#include "offlinerouter.h"
#include "touchhandler.h"
#include <algorithm>

#include "gaml/src/yaml.h"
#include "util/mapProjection.h"
#include "util/glm.h"

#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"
#include "usvg/svgpainter.h"

static void setMarkerProps(Map* map, Waypoint& wp, const std::string& name, const std::string& color, bool dragging = false)
{
  // use marker number as unique id for priority
  Properties props{{{"name", name}, {"color", color}, {"priority", wp.marker}}};
  if(dragging) { props.set("dragging", 1); }
  map->markerSetProperties(wp.marker, std::move(props));
}

static void addRouteStepMarker(Map* map, Waypoint& wp, GpxFile* track)
{
  if(wp.marker <= 0) {
    wp.marker = map->markerAdd();
    map->markerSetStylingFromPath(wp.marker, "layers.route-step.draw.marker");
    map->markerSetPoint(wp.marker, wp.loc.lngLat());
  }
  // use marker number as unique id for priority
  setMarkerProps(map, wp, wp.desc, track->style);
  // label: maneuver icon (sprite) w/ street as attached text, beside the step circle; only for steps with maneuver
  //  keyword (sym), not e.g. route pts w/ desc from imported GPX
  if(wp.sym.empty()) { return; }
  if(wp.labelMarker <= 0) {
    wp.labelMarker = map->markerAdd();
    map->markerSetStylingFromPath(wp.labelMarker, "layers.route-step-label.draw.marker");
    map->markerSetPoint(wp.labelMarker, wp.loc.lngLat());
  }
  Properties props{{{"turn", wp.sym}, {"street", wp.name}, {"color", track->style}, {"priority", wp.labelMarker}}};
  map->markerSetProperties(wp.labelMarker, std::move(props));
}

void RouteEditor::updateMarkers(GpxFile* track)
{
  if(!track->routes.empty() && track->routeMode != "direct") {
    auto& pts = track->routes.back().pts;
    for(size_t ii = 1; ii < pts.size(); ++ii) {
      if(!pts[ii].desc.empty())  // && wp.marker <= 0)
        addRouteStepMarker(app->map.get(), pts[ii], track);
    }
  }

  for(Waypoint& wp : track->waypoints) {
    if(wp.marker <= 0) {
      wp.marker = app->map->markerAdd();
      app->map->markerSetStylingFromPath(wp.marker, "layers.waypoint.draw.marker");
      app->map->markerSetPoint(wp.marker, wp.loc.lngLat());
    }
    setMarkerProps(app->map.get(), wp, wp.name, track->style, &wp == dragWaypt);
  }
}

void RouteEditor::setTrack(GpxFile* track)
{
  activeTrack = track;
  resetHistory();
  insertionWpt.clear();
  retryBtn->setVisible(false);
  waypointsDirty = track != NULL;
}

void RouteEditor::setAutoInsert(bool autoinsert)
{
  if(autoInsertWaypt != autoinsert)
    insertWayptBtn->onClicked();
}

void RouteEditor::populate()
{
  if(!activeTrack || !waypointsDirty) return;
  GpxFile* track = activeTrack;
  bool istrack = track->routes.empty() && !track->tracks.empty();
  waypointsDirty = false;
  setRouteMode(track->routeMode);
  wayptContent->clear();
  for(Waypoint& wp : track->waypoints) {
    if(!wp.name.empty() || showAllWaypts || istrack)
      addWaypointItem(wp);
  }
  updateDistances();
  // for now we'll try to make routes and tracks mutually exclusive
  routeModeBtn->setVisible(!istrack);
  routePluginBtn->setVisible(!istrack);
}

static std::string wayptDetailStr(double distm, double alt, const std::string& desc)
{
  std::string s = MapsApp::distKmToStr(distm/1000);
  if(alt > 0)
    s.append(" | ").append(MapsApp::elevToStr(alt));
  if(!desc.empty()) {
    size_t n0 = s.size();
    s.append(u8" \u2022 ").append(desc);  //u8" \u2022 " -- filled circle
    // note may have several lines (multi-line edit), list item shows one
    std::replace(s.begin() + n0, s.end(), '\n', ' ');
  }
  return s;
}

Waypoint* RouteEditor::nearestRoutePt(const Waypoint& wpt)
{
  float dist = FLT_MAX;
  Waypoint* rtePt = NULL;
  if(activeTrack->routeMode == "direct") {
    for(Waypoint& p : activeTrack->routes.back().pts) {
      double d = lngLatDist(wpt.lngLat(), p.lngLat());
      if(d < dist) {
        dist = d;
        rtePt = &p;
      }
    }
    return rtePt;
  }

  auto r = MapProjection::lngLatToProjectedMeters(wpt.lngLat()) - routeOrigin;
  glm::dvec2 radius = {routeCollider.xpad, routeCollider.ypad};
  do {
    isect2d::AABB<glm::vec2> aabb(r.x - radius.x, r.y - radius.y, r.x + radius.x, r.y + radius.y);
    routeCollider.intersect(aabb, [&](auto& a, auto& b) {
      float d = glm::distance(a.getCentroid(), b.getCentroid());
      if(d < dist) {
        dist = d;
        rtePt = (Waypoint*)(b.m_userData);
      }
      return true;
    }, false);
    if(aabb.min.x < -routeCollider.res_x && aabb.max.x > routeCollider.res_x
        && aabb.min.y < -routeCollider.res_y && aabb.max.y > routeCollider.res_y) { break; }
    radius *= 2;
  } while(!rtePt);

  return rtePt;
}

void RouteEditor::updateDistances()
{
  if(!activeTrack || activeTrack->routes.empty()) return;
  auto& route = activeTrack->routes.back().pts;
  if(route.empty()) return;
  auto wayPtItems = wayptContent->select(".listitem");  //->content->containerNode()->children();

  if(activeTrack->routeMode != "direct") {
    double xmin = DBL_MAX, ymin = DBL_MAX, xmax = DBL_MIN, ymax = DBL_MIN;
    for(const Waypoint& rtept : route) {
      auto r = MapProjection::lngLatToProjectedMeters(rtept.lngLat());
      xmin = std::min(xmin, r.x);
      ymin = std::min(ymin, r.y);
      xmax = std::max(xmax, r.x);
      ymax = std::max(ymax, r.y);
    }

    routeCollider.clear();
    routeCollider.resize({64, 64}, {xmax-xmin, ymax-ymin});
    routeOrigin = {xmin, ymin};
    for(const Waypoint& rtept : route) {
      auto r = MapProjection::lngLatToProjectedMeters(rtept.lngLat()) - routeOrigin;
      isect2d::AABB<glm::vec2> aabb(r.x, r.y, r.x, r.y);
      aabb.m_userData = (void*)(&rtept);
      routeCollider.insert(aabb);
    }
  }

  for(Widget* item : wayPtItems) {
    auto it = activeTrack->findWaypoint(item->node->getStringAttr("__sortkey"));
    Waypoint* rtePt = nearestRoutePt(*it);
    if(!rtePt) continue;  // should never happen
    double distm = rtePt->dist + 1000*lngLatDist(rtePt->lngLat(), it->lngLat());
    double alt = it->loc.alt > 0 ? it->loc.alt : rtePt->loc.alt;
    TextLabel* detail = static_cast<TextLabel*>(item->selectFirst(".detail-text"));
    detail->setText(wayptDetailStr(distm, alt, it->desc).c_str());
    it->dist = rtePt->dist;  // for stats plot
  }
}

void RouteEditor::createRoute(GpxFile* track)
{
  if(track->routes.empty() && !track->tracks.empty()) { return; } // don't add route if track already present
  if(track->routeMode == "draw") { return; }  // don't clear drawn route!
  retryBtn->setVisible(false);
  track->routes.clear();
  track->modified = true;
  if(track->routeMode == "direct") {
    track->routes.emplace_back();
    for(Waypoint& wp : track->waypoints) {
      if(wp.routed)
        track->routes.back().pts.push_back(wp.loc);
    }
    if(onRouteChanged) onRouteChanged(track);
    updateDistances();
  }
  else {
    std::vector<LngLat> pts;
    for(Waypoint& wp : track->waypoints) {
      if(wp.routed)
        pts.push_back(wp.loc.lngLat());
    }
    if(pts.size() < 2) {}
    else if(pluginFn == 0) {
      app->pluginManager->cancelRequests(PluginManager::ROUTE);
      offlineRoute(track->routeMode, pts);
    }
    else {
      cancelOfflineRoute();
      app->pluginManager->jsRoute(pluginFn - 1, track->routeMode, pts);
    }
  }
}

// supporting multiple routes: std::list<std::vector<Waypoint>> altRoutes;
void RouteEditor::addRoute(std::vector<Waypoint>&& route)
{
  if(!activeTrack) return;
  activeTrack->routes.emplace_back();
  activeTrack->routes.back().pts = std::move(route);
  activeTrack->modified = true;
  if(onRouteChanged) onRouteChanged(activeTrack);
  updateDistances();
}

// instruction text from maneuver keyword and street
static std::string routeStepInstr(const std::string& turn, const std::string& street)
{
  std::string side = turn.size() > 4 && turn.compare(turn.size() - 5, 5, "right") == 0 ? "right" : "left";
  std::string s;
  const char* prep = " onto ";
  if(turn == "start") { s = "Start"; prep = " on "; }
  else if(turn == "arrive") { s = "Arrive"; prep = " at "; }
  else if(turn == "continue") s = "Continue";
  else if(turn == "uturn") s = "Make a U-turn";
  else if(turn == "roundabout") { s = "Take the roundabout"; prep = ", "; }  // street is e.g. "Exit 2: X"
  else if(turn.compare(0, 5, "keep_") == 0) s = "Keep " + side;
  else if(turn.compare(0, 6, "slight") == 0) s = "Turn slight " + side;
  else if(turn.compare(0, 5, "sharp") == 0) s = "Turn sharp " + side;
  else if(turn == "left" || turn == "right") s = "Turn " + side;
  else s = "Continue";
  return street.empty() ? s : s + prep + street;
}

// in the future, we can add support for lat,lng instead of wayptidx and find the nearest route pt
void RouteEditor::addRouteStep(const char* instr, int rteptidx, const char* turn, const char* street)
{
  if(!activeTrack || activeTrack->routes.empty() || rteptidx < 0 || activeTrack->routes[0].pts.size() <= size_t(rteptidx)) return;
  Waypoint& wp = activeTrack->routes[0].pts[rteptidx];
  wp.sym = turn;
  wp.name = street;
  wp.desc = instr[0] ? std::string(instr) : routeStepInstr(wp.sym, wp.name);
  addRouteStepMarker(app->map.get(), wp, activeTrack);
}

void RouteEditor::routePluginError(const char* err)
{
  retryBtn->setVisible(true);
  // retry btn is on route edit toolbar!
  if(!routeEditTb->isVisible())
    routeEditBtn->onClicked();
}

void RouteEditor::removeWaypoint(GpxFile* track, const std::string& uid)
{
  if(!track) return;  // should never happen
  auto it = track->findWaypoint(uid);
  if(it == track->waypoints.end()) return;  // also should never happen
  bool routed = it->routed;
  wayptContent->deleteItem(uid);
  if(track == activeTrack && it->uid == insertionWpt)
    insertionWpt.clear();
  track->waypoints.erase(it);
  track->modified = true;
  // wayPtSerial isn't reset when last waypoint is removed: it gives uids, and undo can restore waypoints
  if(track->waypoints.empty())
    hideDirectRoutePreview();  //ui->crossHair->setRoutePreviewOrigin();
  if(routed)
    createRoute(track);
  if(onWaypointsChanged) onWaypointsChanged(track);
  if(track == activeTrack)
    saveHistory();
}

void RouteEditor::editWaypoint(GpxFile* track, const Waypoint& wpt, std::function<void()> callback)
{
  std::string uid = wpt.uid;
  auto titleEdit = createTitledTextEdit("Name");
  auto noteEdit = createTitledTextEdit("Note");
  noteEdit->setMultiline(3, 8);  // before setText()
  titleEdit->setText(wpt.name.c_str());
  noteEdit->setText(wpt.desc.c_str());

  auto onAcceptEdit = [=](){
    auto it = track->findWaypoint(uid);
    it->name = trimStr(titleEdit->text());
    it->desc = noteEdit->text();
    if(it->marker) { setMarkerProps(app->map.get(), *it, it->name, track->style); }
    waypointsDirty = true;
    if(track == activeTrack)
      saveHistory();
    // hack around problem of setPickResult destroying this closure
    //refreshWayptPlaceInfo(track, *it);
    if(callback) callback();  //track, *it);
  };
  //auto editContent = createInlineDialog({titleEdit, noteEdit}, "Apply", onAcceptEdit, onCancelEdit);
  editWayptDialog.reset(createInputDialog({titleEdit, noteEdit}, "Edit Waypoint", "Apply", onAcceptEdit));
  showModalCentered(editWayptDialog.get(), app->gui);  //showInlineDialogModal(editContent);
  app->gui->setFocused(titleEdit->text().empty() ? titleEdit : noteEdit, SvgGui::REASON_TAB);
}

// cut and paste from bookmarks
void RouteEditor::setPlaceInfoSection(GpxFile* track, const Waypoint& wpt)
{
  std::string uid = wpt.uid;
  TextBox* noteText = new TextBox(loadSVGFragment(
      R"(<text class="note-text weak" box-anchor="left" margin="0 10" font-size="12"></text>)"));
  noteText->setText(wpt.desc.c_str());
  noteText->setText(SvgPainter::breakText(static_cast<SvgText*>(noteText->node), ui->getPanelWidth() - 20).c_str());

  Button* chooseListBtn = createListItem(MapsApp::uiIcon("waypoint"), track->title.c_str());
  chooseListBtn->selectFirst(".listitem-separator")->setVisible(false);
  //Button* chooseListBtn = createToolbutton(MapsApp::uiIcon("waypoint"), track->title.c_str(), true);
  Button* removeBtn = createToolbutton(MapsApp::uiIcon("discard"), "Delete");
  Button* addNoteBtn = createToolbutton(MapsApp::uiIcon("edit"), "Edit");

  chooseListBtn->onClicked = [=](){ onShowTrack(track); };

  removeBtn->onClicked = [=](){
    removeWaypoint(track, uid);
    ui->infoContent->selectFirst(".waypt-section")->setVisible(false);
  };

  addNoteBtn->onClicked = [=](){
    auto& wp = *track->findWaypoint(uid);
    editWaypoint(track, wp, [this, track, &wp](){
      app->setPickResult(app->pickResultCoord, wp.name, app->pickResultProps);
      setPlaceInfoSection(track, wp);
    });
  };

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More options");
  Menu* overflowMenu = createMenu(Menu::VERT_LEFT, false);
  overflowBtn->setMenu(overflowMenu);

  overflowMenu->addItem("Add waypoints before", [=](){
    if(track != activeTrack)
      onShowTrack(track);
    if(autoInsertWaypt) { insertWayptBtn->onClicked(); }
    insertionWpt = uid;
  });

  overflowMenu->addItem("Add waypoints after", [=](){
    if(track != activeTrack)
      onShowTrack(track);
    if(autoInsertWaypt) { insertWayptBtn->onClicked(); }
    auto it = track->findWaypoint(uid);
    if(it != track->waypoints.end()) { ++it; }
    insertionWpt = it != track->waypoints.end() ? it->uid : "";
  });

  Widget* toolRow = createRow({chooseListBtn, removeBtn, addNoteBtn, overflowBtn});
  Widget* section = createColumn({toolRow, noteText}, "", "", "hfill");
  Widget* container = ui->infoContent->selectFirst(".waypt-section");
  container->addWidget(section);
  container->setVisible(true);
}

Waypoint* RouteEditor::addWaypoint(Waypoint wpt)
{
  // prevent insertion of duplicate waypoint
  if(!activeTrack->waypoints.empty()) {
    auto it0 = insertionWpt.empty() ? activeTrack->waypoints.end() : activeTrack->findWaypoint(insertionWpt);
    if(it0 != activeTrack->waypoints.end() && it0->lngLat() == wpt.lngLat()) { return NULL; }
    if(it0 != activeTrack->waypoints.begin() && (--it0)->lngLat() == wpt.lngLat()) { return NULL; }
  }

  if(autoInsertWaypt) {
    insertionWpt.clear();
    Waypoint* rtept = nearestRoutePt(wpt);
    if(rtept) {
      float mindist = FLT_MAX;
      for(const Waypoint& p : activeTrack->waypoints) {
        if(p.routed && p.dist > rtept->dist && p.dist < mindist) {
          mindist = p.dist;
          insertionWpt = p.uid;
        }
      }
    }
  }

  auto it = activeTrack->addWaypoint(wpt, insertionWpt);
  std::string uid = it->uid;
  bool istrack = activeTrack->routes.empty() && !activeTrack->tracks.empty();
  // we want to show all points in measure mode
  if(it->name.empty() && ((activeTrack == navRoute && navRoute->routeMode == "direct") || istrack))
    it->name = fstring("Waypoint %d", activeTrack->wayPtSerial);
  if(it->loc.alt == 0) {
    app->getElevation(it->lngLat(), [=](double ele){
      if(!activeTrack) return;
      auto it1 = activeTrack->findWaypoint(uid);
      if(it1 != activeTrack->waypoints.end()) {
        it1->loc.alt = ele;
      }
    });
  }

  if(activeTrack->waypoints.size() == 1 && it->name.empty() && istrack)
    it->name = "Start";
  if(showAllWaypts || !it->name.empty())
    addWaypointItem(*it, insertionWpt);
  if(replaceWaypt && !insertionWpt.empty()) {
    removeWaypoint(activeTrack, insertionWpt);
    insertionWpt.clear();
  }
  if(it->routed)
    createRoute(activeTrack);
  if(it->marker <= 0)
    updateMarkers(activeTrack);  // create marker for waypoint if it hasn't been yet
  if(onWaypointsChanged) onWaypointsChanged(activeTrack);
  saveHistory();
  return &(*it);
}

bool RouteEditor::onPickResult()
{
  if(!activeTrack || !(tapToAddWaypt || stealPickResult || replaceWaypt))
    return false;
  // make lat,lng markers nameless so they can be hidden easily
  addWaypoint({app->pickResultCoord, app->pickResultName, "", app->pickResultProps});
  return true;
}

bool RouteEditor::tapEvent(LngLat location)
{
  if(!activeTrack || !tapToAddWaypt || stealPickResult || replaceWaypt)
    return false;
  addWaypoint({location, ""});
  return true;
}

void RouteEditor::startWayptDrag(Waypoint* wp)
{
  app->drawOnMap = true;
  dragWaypt = wp;
  setMarkerProps(app->map.get(), *wp, wp->name, activeTrack->style, true);
  glm::dvec2 scr;
  app->map->lngLatToScreenPosition(wp->loc.lng, wp->loc.lat, &scr.x, &scr.y);
  dragOffset = glm::vec2(scr) - glm::vec2(app->gui->prevFingerPos.x, app->gui->prevFingerPos.y)*float(app->gui->paintScale);
  dragPos = wp->loc.lngLat();
  dragPanArmed = false;
}

// move dragged marker to current finger position
void RouteEditor::updateWayptDrag()
{
  float s = app->gui->paintScale;
  glm::vec2 finger = glm::vec2(app->gui->prevFingerPos.x, app->gui->prevFingerPos.y)*s;
  glm::vec2 p = finger + dragOffset;
  // for touch, move marker above finger so it isn't hidden; gradually, so it doesn't jump when drag starts
  const SDL_TouchFingerEvent& press = app->gui->pressEvent.tfinger;
  if(press.touchId != SDL_TOUCH_MOUSEID && press.touchId != PenPointerPen)
    p.y -= std::min(40*s, glm::distance(finger, glm::vec2(press.x, press.y)*s));
  LngLat r;
  if(!app->map->screenPositionToLngLat(p.x, p.y, &r.longitude, &r.latitude)) return;
  dragPos = r;
  app->map->markerSetPoint(dragWaypt->marker, r);
}

// auto-pan velocity (pixels/sec) for drag at screen pos p, nonzero if p is near edge of visible part of map
glm::vec2 RouteEditor::dragEdgeVel(glm::vec2 p)
{
  float s = app->gui->paintScale;
  float margin = 40*s, maxv = 800*s;
  Rect vis = app->getMapViewport();  // excludes panel in narrow layout
  vis.top += ui->topInset*s;
  if(!ui->currLayout->node->hasClass("window-layout-narrow")) {
    // wide layout: panel (or just main toolbar) floats over top left of map
    Rect pb = ui->currLayout->selectFirst(".panel-layout")->node->bounds()*s;
    if(p.y < pb.bottom)
      vis.left = pb.right;
  }
  glm::vec2 v(0, 0);
  if(p.x < vis.left + margin) v.x = p.x - (vis.left + margin);
  else if(p.x > vis.right - margin) v.x = p.x - (vis.right - margin);
  if(p.y < vis.top + margin) v.y = p.y - (vis.top + margin);
  else if(p.y > vis.bottom - margin) v.y = p.y - (vis.bottom - margin);
  return glm::clamp(v/margin, -1.0f, 1.0f)*maxv;
}

// called each frame; pans map if dragged waypoint is near edge; returns true if another frame is needed
bool RouteEditor::dragAutoPan(double dt)
{
  if(!dragWaypt) return false;
  glm::vec2 p = glm::vec2(app->gui->prevFingerPos.x, app->gui->prevFingerPos.y)*float(app->gui->paintScale);
  glm::vec2 v = dragEdgeVel(p);
  // don't auto-pan until finger has been outside edge zone (e.g. if drag starts near edge)
  if(v == glm::vec2(0, 0) || !dragPanArmed) {
    dragPanArmed = dragPanArmed || v == glm::vec2(0, 0);
    return false;
  }
  glm::vec2 d = v*float(std::min(dt, 0.05));  // limit step after idle period
  app->map->handlePanGesture(p.x, p.y, p.x - d.x, p.y - d.y);
  updateWayptDrag();
  return true;
}

void RouteEditor::fingerEvent(int action, LngLat pos)
{
  if(!activeTrack) { return; }
  if(dragWaypt) {
    // waypoint dragging - marker position is calculated from finger screen pos instead of pos
    if(action == 0)
      updateWayptDrag();  // auto-pan near edge is handled by dragAutoPan()
    else if(action < 0) {
      if(action == -1) {
        updateWayptDrag();
        if(dragPos != dragWaypt->lngLat()) {
          // waypoint is no longer at picked place, so clear name if from pick result or current location
          if(!dragWaypt->props.empty() || dragWaypt->name == "Start" ||
              dragWaypt->name == lngLatToStr(dragWaypt->lngLat())) {
            dragWaypt->name.clear();
            dragWaypt->props.clear();
          }
          dragWaypt->loc = Location{0, dragPos.latitude, dragPos.longitude, 0,0,0,0,0,0,0};
          std::string uid = dragWaypt->uid;
          app->getElevation(dragPos, [this, uid, track = activeTrack](double ele){
            if(activeTrack != track) return;
            auto it = track->findWaypoint(uid);
            if(it != track->waypoints.end())
              it->loc.alt = ele;
          });
        }
      }
      else
        app->map->markerSetPoint(dragWaypt->marker, dragWaypt->loc.lngLat());
      // re-route even if canceled in case this was newly inserted waypoint; user is free to delete
      dragWaypt->routed = true;
      waypointsDirty = true;
      dragWaypt = NULL;
      app->drawOnMap = false;
      onShowTrack(activeTrack);
      createRoute(activeTrack);
      saveHistory(std::exchange(dragInserted, false));
    }
    return;
  }
  // track drawing
  if(action < -1) {
    if(!activeTrack->routes.empty())
      activeTrack->routes.pop_back();
  }
  else {
    activeTrack->modified = true;
    if(action > 0 || activeTrack->routes.empty())
      activeTrack->routes.emplace_back();
    activeTrack->routes.back().pts.push_back(Waypoint(pos));
    // request elevation for point
    size_t rteidx = activeTrack->routes.size() - 1;
    size_t ptidx = activeTrack->routes.back().pts.size()-1;
    app->getElevation(pos, [this, rteidx, ptidx, track = activeTrack](double ele){
      if(activeTrack != track || track->routes.size() <= rteidx || track->routes[rteidx].pts.size() <= ptidx) return;
      track->routes[rteidx].pts[ptidx].loc.alt = ele;
      if(onRouteChanged) onRouteChanged(activeTrack);
    });
  }
  if(onRouteChanged) onRouteChanged(activeTrack);
}

// long press on route inserts waypoint (at nearest position along route) and starts dragging it
void RouteEditor::insertWayptAndDrag(LngLat pos)
{
  Waypoint wp{pos, ""};
  wp.routed = false;
  auto prev = std::exchange(autoInsertWaypt, true);
  Waypoint* pwp = addWaypoint(wp);
  autoInsertWaypt = prev;
  if(!pwp) { return; }
  startWayptDrag(pwp);
  dragInserted = true;
  if(app->touchHandler->touchPoints.size() != 1)   // finger already lifted
    fingerEvent(-2, pwp->loc.lngLat());
}

void RouteEditor::addWaypointItem(Waypoint& wp, const std::string& nextuid)
{
  std::string uid = wp.uid;
  std::string wpname = wp.name.empty() ? lngLatToStr(wp.lngLat()) : wp.name;
  std::string desc = wayptDetailStr(wp.dist, wp.loc.alt, wp.desc);
  Button* item = createListItem(MapsApp::uiIcon("waypoint"), wpname.c_str(), desc.c_str());
  Widget* container = item->selectFirst(".child-container");

  item->onClicked = [this, uid](){
    //if(activeTrack == &navRoute && navRoute.routeMode != "direct") {
    //  replaceWaypt = true;
    //  insertionWpt = uid;
    //  ui->showPanel(app->mapsSearch->searchPanel, true);
    //}
    //else {
      auto it = activeTrack->findWaypoint(uid);
      bool wasTapToAdd = std::exchange(tapToAddWaypt, false);
      app->setPickResult(it->lngLat(), it->name, it->props);
      tapToAddWaypt = wasTapToAdd;
      setPlaceInfoSection(activeTrack, *it);
    //}
  };

  if(!activeTrack->routes.empty() || activeTrack->tracks.empty()) {
    Button* routeBtn = createToolbutton(MapsApp::uiIcon("track"), "Route");
    container->addWidget(routeBtn);
    routeBtn->setChecked(wp.routed);
    routeBtn->onClicked = [=](){
      auto it = activeTrack->findWaypoint(uid);
      it->routed = !it->routed;
      routeBtn->setChecked(it->routed);
      createRoute(activeTrack);
      saveHistory();
    };
  }

  Button* editBtn = createToolbutton(MapsApp::uiIcon("edit"), "Edit");
  editBtn->onClicked = [=](){
    auto it = activeTrack->findWaypoint(uid);
    editWaypoint(activeTrack, *it, [this](){ onShowTrack(activeTrack); });
  };
  container->addWidget(editBtn);

  Button* discardBtn = createToolbutton(MapsApp::uiIcon("discard"), "Remove");
  discardBtn->onClicked = [=](){ removeWaypoint(activeTrack, uid); };
  container->addWidget(discardBtn);

  wayptContent->addItem(uid, item, nextuid);

  wayptContent->onReorder = [=](std::string key, std::string next){
    auto itsrc = activeTrack->findWaypoint(key);
    auto itnext = next.empty() ? activeTrack->waypoints.end() : activeTrack->findWaypoint(next);
    bool routed = itsrc->routed;
    if(itsrc < itnext)  // moved down
      std::rotate(itsrc, itsrc+1, itnext);
    else  // moved up
      std::rotate(itnext, itsrc, itsrc+1);
    if(routed)
      createRoute(activeTrack);
    saveHistory();
  };
}

bool RouteEditor::findPickedWaypoint(GpxFile* track)
{
  for(auto& wpt : track->waypoints) {
    if(app->pickedMarkerId == wpt.marker) {
      bool wasTapToAdd = std::exchange(tapToAddWaypt, false);
      app->setPickResult(wpt.lngLat(), wpt.name, wpt.props);
      tapToAddWaypt = wasTapToAdd;
      setPlaceInfoSection(track, wpt);
      app->pickedMarkerId = 0;
      return true;
    }
  }
  return false;
}

void RouteEditor::onMapChange()
{
  if(!activeTrack) return;
  // update polyline marker in direct mode
  if(directRoutePreview && activeTrack->routeMode == "direct" && !activeTrack->waypoints.empty()) {
    auto it = insertionWpt.empty() ? activeTrack->waypoints.end() : activeTrack->findWaypoint(insertionWpt);
    LngLat mappos = (--it)->lngLat();
    LngLat mapcenter = app->getMapCenter();
    Point scrpos, scrcenter;
    app->map->lngLatToScreenPosition(mapcenter.longitude, mapcenter.latitude, &scrcenter.x, &scrcenter.y);
    app->map->lngLatToScreenPosition(mappos.longitude, mappos.latitude, &scrpos.x, &scrpos.y);
    ui->crossHair->setRoutePreviewOrigin((scrpos - scrcenter)/MapsApp::gui->paintScale);
    double distkm = lngLatDist(mappos, app->getMapCenter());
    double distm = 1000*distkm;
    std::string mainstr = MapsApp::distKmToStr(distkm);
    // elevation (if available)
    double dz = 0, jut = 0;
    if(it->loc.alt != 0) {
      double elev = app->getElevation(app->getMapCenter());
      if(elev != 0) {
        dz = elev - it->loc.alt;
        mainstr += (dz > 0 ? " | +" : " | ") + MapsApp::elevToStr(dz);
        jut = dz*dz/std::sqrt(distm*distm + dz*dz);
      }
    }
    // bearing and change in bearing from prev segment
    double bearing = 180*lngLatBearing(mappos, app->getMapCenter())/M_PI;
    std::string detailstr = fstring(u8"%.1f\u00B0", bearing < 0 ? bearing + 360 : bearing);
    if(it != activeTrack->waypoints.begin() && distkm > 0) {
      LngLat prevpt = (--it)->lngLat();
      double bchange = bearing - 180*lngLatBearing(prevpt, mappos)/M_PI;
      if(bchange > 180) bchange -= 360;
      else if(bchange < -180) bchange += 360;
      detailstr += fstring(u8" (%+.1f\u00B0)", bchange);
    }
    if(dz != 0 && distm > 0) {
      detailstr += fstring(" | %.1f%%", 100*dz/distm);
    }
    // don't show jut for multi-step measurements
    if(activeTrack->waypoints.size() < 2 && jut > 100) {
      detailstr += " | Jut " + MapsApp::elevToStr(jut);
    }
    previewDistText->setVisible(true);
    previewDistText->selectFirst(".main-text")->setText(mainstr.c_str());
    previewDistText->selectFirst(".detail-text")->setText(detailstr.c_str());
  }
}

void RouteEditor::onMarkerLongPress()
{
  if(!activeTrack) { return; }
  for(auto& wpt : activeTrack->waypoints) {
    if(app->pickedMarkerId == wpt.marker) {
      app->pickedMarkerId = 0;
      if(app->touchHandler->touchPoints.size() == 1)  // finger still down?
        startWayptDrag(&wpt);
      break;
    }
  }
}

void RouteEditor::addPlaceActions(Toolbar* tb, const Waypoint& hoverLoc)
{
  Button* addWptBtn = createActionbutton(MapsApp::uiIcon("waypoint"), "Add waypoint", true);
  addWptBtn->onClicked = [=](){
    std::string nm = app->currLocPlaceInfo ? "Location at " + ftimestr("%H:%M:%S %F") : app->pickResultName;
    addWaypoint(app->pickResultCoord == hoverLoc.lngLat() ?
        hoverLoc : Waypoint{app->pickResultCoord, nm, "", app->pickResultProps});
    onShowTrack(activeTrack);  // go back to waypoint list
  };

  Menu* addWptMenu = createMenu(Menu::VERT, false);
  addWptMenu->addItem("Prepend", [=](){
    auto prev = std::exchange(insertionWpt, activeTrack->waypoints.front().uid);
    addWptBtn->onClicked();
    insertionWpt = prev;
  });
  addWptMenu->addItem("Auto insert", [=](){
    auto prev = std::exchange(autoInsertWaypt, true);
    addWptBtn->onClicked();
    autoInsertWaypt = prev;
  });
  addWptMenu->addItem("Append", [=](){
    auto prev = std::exchange(insertionWpt, "");
    addWptBtn->onClicked();
    insertionWpt = prev;
  });
//#if PLATFORM_DESKTOP  // autoclose menu doesn't work w/ touch inside ScrollWidget!
//    addWptMenu->autoClose = true;
//    addWptBtn->setMenu(addWptMenu);
//#endif
  setupLongPressMenu(addWptBtn, addWptMenu);
  tb->addWidget(addWptBtn);
}

void RouteEditor::setRouteMode(const std::string& mode)
{
  auto parts = splitStr<std::vector>(mode.c_str(), '-');
  const char* icon = "segment";  // mode == "direct"
  if(parts.empty()) {}
  else if(parts[0] == "draw") icon = "scribble";
  else if(parts[0] == "walk") icon = "walk";
  else if(parts[0] == "bike") icon = "bike";
  else if(parts[0] == "drive") icon = "car";
  routeModeBtn->setIcon(MapsApp::uiIcon(icon));
  //previewRoute.clear();
  if(directRoutePreview && mode == "direct")
    onMapChange();
  else
    hideDirectRoutePreview();  //ui->crossHair->setRoutePreviewOrigin();
  app->drawOnMap = routeEditTb->isVisible() && mode == "draw";
  routeEditTb->node->invalidate(true);  // toolbar layout depends on mode (see adjFn)
  if(!activeTrack || activeTrack->routeMode == mode) return;
  activeTrack->routeMode = mode;
  updateUndoBtns();
  app->config["tracks"]["routemode"] = mode;
  createRoute(activeTrack);
}

void RouteEditor::hideDirectRoutePreview()
{
  previewDistText->setVisible(false);
  ui->crossHair->setRoutePreviewOrigin();
}

static bool sameWaypoints(const std::vector<Waypoint>& a, const std::vector<Waypoint>& b)
{
  if(a.size() != b.size()) return false;
  for(size_t ii = 0; ii < a.size(); ++ii) {
    const Waypoint& wa = a[ii];
    const Waypoint& wb = b[ii];
    if(wa.uid != wb.uid || wa.loc.lat != wb.loc.lat || wa.loc.lng != wb.loc.lng || wa.routed != wb.routed
        || wa.name != wb.name || wa.desc != wb.desc || wa.props != wb.props)
      return false;
  }
  return true;
}

void RouteEditor::resetHistory()
{
  wayptHistory.clear();
  histPos = 0;
  if(activeTrack)
    wayptHistory.push_back(activeTrack->waypoints);  // copies w/o markers (UniqueMarkerID copy is 0)
  updateUndoBtns();
}

// call after each edit of active track's waypoints; replaceLast to merge w/ previous edit (e.g. insert + drag)
void RouteEditor::saveHistory(bool replaceLast)
{
  static constexpr size_t maxHistory = 50;
  if(!activeTrack || wayptHistory.empty()) return;
  if(sameWaypoints(activeTrack->waypoints, wayptHistory[histPos])) return;  // e.g. drag canceled
  if(replaceLast && histPos > 0) --histPos;
  wayptHistory.resize(histPos + 1);  // discard redo states
  wayptHistory.push_back(activeTrack->waypoints);
  if(wayptHistory.size() > maxHistory)
    wayptHistory.erase(wayptHistory.begin(), wayptHistory.begin() + (wayptHistory.size() - maxHistory));
  histPos = wayptHistory.size() - 1;
  updateUndoBtns();
}

void RouteEditor::restoreHistory(size_t pos)
{
  if(!activeTrack || pos >= wayptHistory.size()) return;
  histPos = pos;
  // move assign a copy so old waypoints (and their markers) are destroyed: copy assignment of UniqueMarkerID
  //  keeps existing handle, which would leave markers on the wrong waypoints
  activeTrack->waypoints = std::vector<Waypoint>(wayptHistory[pos]);
  activeTrack->modified = true;
  dragWaypt = NULL;
  insertionWpt.clear();
  waypointsDirty = true;
  onShowTrack(activeTrack);  // rebuild waypoint list
  updateMarkers(activeTrack);  // create markers
  createRoute(activeTrack);
  if(onWaypointsChanged) onWaypointsChanged(activeTrack);
  // as for removeWaypoint() and setRouteMode(): preview line from last waypoint to crosshair
  if(activeTrack->waypoints.empty())
    hideDirectRoutePreview();
  else if(directRoutePreview && activeTrack->routeMode == "direct")
    onMapChange();
  updateUndoBtns();
}

void RouteEditor::updateUndoBtns()
{
  if(!undoBtn) return;
  // drawn route isn't computed from waypoints, so undo would do nothing useful
  bool draw = activeTrack && activeTrack->routeMode == "draw";
  undoBtn->setEnabled(!draw && histPos > 0);
  redoBtn->setEnabled(!draw && histPos + 1 < wayptHistory.size());
}

void RouteEditor::toggleRouteEdit(bool show)
{
  routeEditBtn->setChecked(show);
  routeEditTb->setVisible(show);
  ui->crossHair->setVisible(show);
  directRoutePreview = show;
  app->drawOnMap = show && activeTrack->routeMode == "draw";
  //setRouteMode(activeTrack->routeMode);  // update previewMarker
}

RouteEditor::RouteEditor(MapsApp* _app) : Widget(new SvgG), app(_app), ui(_app->ui.get())
{
  node->addClass("col-layout");
  node->setAttribute("box-anchor", "fill");
  node->setAttribute("layout", "flex");
  node->setAttribute("flex-direction", "column");

  static const char* previewDistSVG = R"(
    <g layout="box" box-anchor="vfill">
      <text class="main-text" box-anchor="left" margin="0 10 6 10"></text>
      <text class="detail-text weak" box-anchor="left bottom" margin="0 10 2 10" font-size="12"></text>
    </g>
  )";

  wayptContent = new DragDropList;

  saveRouteBtn = createToolbutton(MapsApp::uiIcon("save"), "Save");
  saveRouteBtn->onClicked = [this](){ if(onSaveRoute) onSaveRoute(); };

  // route provider 0 is the built-in offline router, followed by plugins
  routePluginBtn = createToolbutton(MapsApp::uiIcon("plugin"), "Plugin");
  std::vector<std::string> pluginTitles = {"Offline"};
  for(auto& fn : app->pluginManager->routeFns)
    pluginTitles.push_back(fn.title.c_str());
  // default to the last plugin (hack to pick valhalla)
  pluginFn = std::min(pluginTitles.size()-1, app->config["tracks"]["plugin"].as<size_t>(INT_MAX));
  Menu* routePluginMenu = createRadioMenu(pluginTitles, [=](size_t idx){
    app->config["tracks"]["plugin"] = pluginFn = idx;
    if(activeTrack && activeTrack->routeMode != "direct")
      createRoute(activeTrack);
  }, pluginFn);
  routePluginBtn->setMenu(routePluginMenu);

  routeModeBtn = createToolbutton(MapsApp::uiIcon("segment"), "Routing");
  Menu* routeModeMenu = createMenu(Menu::VERT_LEFT);
  routeModeMenu->addItem("Direct", MapsApp::uiIcon("segment"), [=](){ setRouteMode("direct"); });
  routeModeMenu->addItem("Draw", MapsApp::uiIcon("scribble"), [=](){ setRouteMode("draw"); });
  routeModeMenu->addItem("Walk", MapsApp::uiIcon("walk"), [=](){ setRouteMode("walk"); });
  routeModeMenu->addItem("Cycle", MapsApp::uiIcon("bike"), [=](){ setRouteMode("bike"); });
  routeModeMenu->addItem("Drive", MapsApp::uiIcon("car"), [=](){ setRouteMode("drive"); });
  routeModeBtn->setMenu(routeModeMenu);

  Button* showAllWptsBtn = createCheckBoxMenuItem("Show untitled waypoints");
  showAllWptsBtn->onClicked = [=](){
    showAllWaypts = !showAllWaypts;
    showAllWptsBtn->setChecked(showAllWaypts);
    waypointsDirty = true;
    onShowTrack(activeTrack);
  };
  showAllWptsBtn->setChecked(showAllWaypts);
  showAllWptsItem = showAllWptsBtn;

  // route edit toolbar - I think this will eventually be a floating toolbar
  previewDistText = new Widget(loadSVGFragment(previewDistSVG));  //setMargins(6, 10);

  retryBtn = createToolbutton(MapsApp::uiIcon("retry"), "Retry");
  retryBtn->onClicked = [=](){ createRoute(activeTrack); };
  retryBtn->setVisible(false);

  Button* mapCenterWayptBtn = createToolbutton(MapsApp::uiIcon("crosshair"), "Add map center");
  mapCenterWayptBtn->onClicked = [=](){ addWaypoint({app->getMapCenter(), ""}); };

  Button* searchWayptBtn = createToolbutton(MapsApp::uiIcon("search"), "Add from search");
  searchWayptBtn->onClicked = [=](){ stealPickResult = true; ui->showPanel(app->mapsSearch->searchPanel, true); };

  Button* bkmkWayptBtn = createToolbutton(MapsApp::uiIcon("pin"), "Add from bookmarks");
  bkmkWayptBtn->onClicked = [=](){ stealPickResult = true; ui->showPanel(app->mapsBookmarks->listsPanel, true); };

  Button* rteEditOverflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More options");
  Menu* rteEditOverflow = createMenu(Menu::VERT_LEFT);
  rteEditOverflowBtn->setMenu(rteEditOverflow);

  // search and bookmark buttons move here if there isn't room on toolbar (see adjFn below)
  Button* searchWayptItem = rteEditOverflow->addItem("Add from search", MapsApp::uiIcon("search"),
      [=](){ searchWayptBtn->onClicked(); });
  Button* bkmkWayptItem = rteEditOverflow->addItem("Add from bookmarks", MapsApp::uiIcon("pin"),
      [=](){ bkmkWayptBtn->onClicked(); });
  searchWayptItem->setVisible(false);
  bkmkWayptItem->setVisible(false);

  rteEditOverflow->addItem("Clear route", [this](){
    if(!activeTrack->routes.empty())
      activeTrack->routes.pop_back();
    if(onRouteChanged) onRouteChanged(activeTrack);
  });

  rteEditOverflow->addItem("Reverse route", [this](){
    std::reverse(activeTrack->waypoints.begin(), activeTrack->waypoints.end());
    waypointsDirty = true;
    onShowTrack(activeTrack);
    createRoute(activeTrack);
    saveHistory();
  });

  Button* tapToAddWayptBtn = createCheckBoxMenuItem("Tap to add waypoint");
  tapToAddWayptBtn->onClicked = [=](){
    tapToAddWaypt = !tapToAddWaypt;
    tapToAddWayptBtn->setChecked(tapToAddWaypt);
  };
  tapToAddWayptBtn->setChecked(tapToAddWaypt);
  rteEditOverflow->addItem(tapToAddWayptBtn);

  insertWayptBtn = createCheckBoxMenuItem("Auto insert waypoint");
  insertWayptBtn->onClicked = [=](){
    autoInsertWaypt = !autoInsertWaypt;
    insertWayptBtn->setChecked(autoInsertWaypt);
    if(autoInsertWaypt) { insertionWpt.clear(); }
  };
  insertWayptBtn->setChecked(autoInsertWaypt);
  rteEditOverflow->addItem(insertWayptBtn);

  undoBtn = createToolbutton(MapsApp::uiIcon("undo"), "Undo");
  undoBtn->onClicked = [this](){ if(histPos > 0) restoreHistory(histPos - 1); };
  redoBtn = createToolbutton(MapsApp::uiIcon("redo"), "Redo");
  redoBtn->onClicked = [this](){ restoreHistory(histPos + 1); };
  updateUndoBtns();

  Toolbar* rteEditToolbar = createToolbar({ previewDistText, createStretch(),
      retryBtn, undoBtn, redoBtn, mapCenterWayptBtn, searchWayptBtn, bkmkWayptBtn, rteEditOverflowBtn });
  // direct mode shows distance etc. to crosshair (previewDistText) on left; if there isn't room for it, move
  //  search and bookmark buttons (less likely to be used in direct mode) to overflow menu.  Decision depends
  //  only on width and mode, not on current width of previewDistText (changes as map moves) or visibility of
  //  retry btn (shown only for routing errors, i.e. never in direct mode), so buttons don't jump around
  AutoAdjContainer* rteEditAdj = new AutoAdjContainer(new SvgG(), rteEditToolbar);
  rteEditAdj->node->setAttribute("box-anchor", "hfill");
  rteEditAdj->adjFn = [=, btnw = real(0)](const Rect& src, const Rect& dest) mutable {
    static constexpr real previewTextWidth = 140;  // room for usual distance | elev, bearing | slope text
    // buttons shrink if toolbar is too narrow, so use largest width seen
    btnw = std::max(btnw, mapCenterWayptBtn->node->bounds().width());
    // undo, redo, map center, search, bookmarks, overflow
    bool narrow = activeTrack && activeTrack->routeMode == "direct" && dest.width() < previewTextWidth + 6*btnw;
    if(searchWayptBtn->isVisible() != narrow) return;  // no change
    searchWayptBtn->setVisible(!narrow);
    bkmkWayptBtn->setVisible(!narrow);
    searchWayptItem->setVisible(narrow);
    bkmkWayptItem->setVisible(narrow);
    rteEditAdj->repeatLayout(dest);
  };
  routeEditTb = rteEditAdj;

  addWidget(routeEditTb);
  addWidget(wayptContent);

  routeEditBtn = createToolbutton(MapsApp::uiIcon("draw-track"), "Edit Route");
  routeEditBtn->onClicked = [=](){
    toggleRouteEdit(!routeEditBtn->isChecked());
    setRouteMode(activeTrack->routeMode);  // update previewMarker
  };
  routeEditTb->setVisible(false);

  toolbarRow = createRow({saveRouteBtn, routeEditBtn, routeModeBtn, routePluginBtn}, "", "", "");

  addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SvgGui::VISIBLE) {
      replaceWaypt = false;  // clear this when coming back from search, regardless of point choosen or not
      stealPickResult = false;
      directRoutePreview = routeEditTb->isVisible();
      ui->crossHair->setVisible(directRoutePreview);
      if(waypointsDirty)
        onShowTrack(activeTrack);
    }
    else if(event->type == SvgGui::INVISIBLE) {
      directRoutePreview = false;
      app->drawOnMap = false;
      ui->crossHair->setVisible(false);
      hideDirectRoutePreview();  //ui->crossHair->setRoutePreviewOrigin();
    }
    return false;
  });
}
