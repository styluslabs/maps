#include "tracks.h"
#include "mapsapp.h"
#include "mapsgui.h"
#include "util.h"
#include "mapwidgets.h"
#include "plugins.h"
#include "mapsearch.h"
#include "bookmarks.h"
#include "trackplot.h"
#include "routeeditor.h"
#include "offlinerouter.h"
#include "touchhandler.h"

#include "gaml/src/yaml.h"
#include "util/mapProjection.h"
#include "util/glm.h"

#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"
#include "usvg/svgpainter.h"
#include "usvg/svgparser.h"  // for parseColor


void MapsTracks::updateLocation(const Location& loc)
{
  if(!recordTrack)
    return;
  auto& locs = recordedTrack.tracks.back().pts;
  if(loc.poserr > 50 || (locs.empty() && loc.poserr > 25))
    return;
  if(locs.empty()) {
    locs.emplace_back(loc);
    locs.back().dist = 0;
  }
  else {
    auto& prev = locs.back();
    // since altitude is less precise than pos, I don't think we should do sqrt(dist^2 + vert^2)
    double dist = 1000*lngLatDist(loc.lngLat(), prev.lngLat());
    double vert = loc.alt - prev.loc.alt;
    double dt = loc.time - prev.loc.time;
    if(dt <= 0) return;
    // update speed even if point is rejected
    double a = std::exp(-dt*speedInvTau);
    // GPS speed can be more accurate than dist/time due to e.g. doppler measurements of GPS signal
    double spd = std::isnan(loc.spd) ? dist/dt : loc.spd;
    currSpeed = a*currSpeed + (1-a)*spd;
    // GPS position wanders while stationary; distance from last point is included when moving again
    if(filterStationary && motionDetector.update(loc, prev.loc))
      return;
    // note MapsApp::updateLocation() has already filtered out points w/ poserr increased too much vs. prev
    if(dist < minTrackDist && dt < minTrackTime && std::abs(vert) < minTrackDist)
      return;
    lastTrackPtTime = mSecSinceEpoch();
    plotView->setDirty();
    if(loc.spd > 0 && !recordedTrack.hasSpeed) {  // comparison false for NaN
      recordedTrack.hasSpeed = true;
      recordStats = TrackStats(true, true, speedInvTau, vertSpeedWindow);  // speeds are no longer estimated
    }
    double d0 = prev.dist;
    locs.emplace_back(loc);
    locs.back().dist = d0 + dist;
    //if(std::isnan(loc.spd))
      locs.back().loc.spd = currSpeed; //dist/dt;
    if(!app->appSuspended) {
      if(recordedTrack.visible || activeTrack == &recordedTrack)
        updateTrackMarker(&recordedTrack);  // rebuild marker
      if(activeTrack == &recordedTrack || (!activeTrack && tracksPanel->isVisible()))
        updateStats(&recordedTrack);
    }
  }

  updateNotification();

  if(recordedTrack.modified || locs.size() == 1) {
    recordedTrack.modified = !saveTrack(&recordedTrack);
    return;
  }
  // append point to GPX file in case process is killed - pugixml will ignore the missing closing tags
  if(!recordGPXStrm) {
    recordGPXStrm = std::make_unique<FileStream>(recordedTrack.filename.c_str(), "rb+");
    // don't bother truncating since single <trkpt> node is over 30 bytes
    recordBaroOffset = INFINITY;  // so first point written has baro offset (or "nan")
    if(!recordGPXStrm->is_open()) {
      LOGE("Error opening stream for %s", recordedTrack.filename.c_str());
      assert(0);  // file not created yet?
    }
    else {
      // this is intended to prevent future changes from silently breaking track recording
      // expected tail is "</trkseg>\n</trk>\n</gpx>\n"
      std::string tail(60, ' ');
      recordGPXStrm->seek(-60, SEEK_END);
      tail.resize(recordGPXStrm->read(&tail[0], 60));
      size_t tailpos = tail.rfind("</trkseg>");
      if(tailpos == std::string::npos) {
        recordGPXStrm->close();
        LOGE("Unexpected GPX file ending: %s", tail.c_str());
        assert(0);
      }
      else
        recordGPXStrm->seek(-int(tail.size() - tailpos), SEEK_END);
    }
  }
  if(!recordGPXStrm->is_open()) return;
  PugiXMLWriter writer(*recordGPXStrm);
  pugi::xml_document xmldoc;
  pugi::xml_node trkpt = xmldoc.append_child("trkpt");
  saveWaypoint(trkpt, locs.back(), recordedTrack.hasSpeed, false, &recordBaroOffset);
  trkpt.print(writer, "  ", pugi::format_default | pugi::format_no_declaration);
  // Android kills w/ SIGKILL, so stdio buffer would be lost; once written, data survives process death
  recordGPXStrm->flush();
}

FILE* MapsTracks::getSensorLog()
{
  if(!sensorLog && logSensors && recordTrack && !recordedTrack.filename.empty()) {
    sensorLog = fopen((recordedTrack.filename + ".sensors.csv").c_str(), "ab");
    if(sensorLog)
      fputs("# L,time,lat,lng,poserr,alt,alterr,dir,spd,spderr | P,time,hPa | S,time,nsteps\n", sensorLog);
  }
  return sensorLog;
}

void MapsTracks::logLocation(const Location& loc)
{
  if(!recordTrack || !getSensorLog()) return;
  fprintf(sensorLog, "L,%.3f,%.7f,%.7f,%.1f,%.2f,%.1f,%.1f,%.2f,%.2f\n", loc.time, loc.lat, loc.lng,
      loc.poserr, loc.alt, loc.alterr, loc.dir, loc.spd, loc.spderr);
  fflush(sensorLog);  // Android kills w/ SIGKILL
}

void MapsTracks::updatePressure(double time, double hPa)
{
  if(!useBaro) return;
  baroFilter.addPressure(time, hPa);  // duplicates (activity and service while recording) are ignored
  if(getSensorLog())
    fprintf(sensorLog, "P,%.3f,%.4f\n", time, hPa);  // flushed w/ next location
}

void MapsTracks::updateSteps(double time, int nsteps)
{
  if(!recordTrack) return;
  motionDetector.addSteps(time, nsteps);
  if(getSensorLog())
    fprintf(sensorLog, "S,%.3f,%d\n", time, nsteps);
}

int MapsTracks::serviceState() const
{
  return MapsApp::SERVICE_RECORD | (useBaro ? MapsApp::SERVICE_BARO : 0)
      | (usePedometer && filterStationary ? MapsApp::SERVICE_STEPS : 0);
}

Location MapsTracks::fuseLocation(const Location& loc)
{
  Location res(loc);
  if(useBaro)
    baroFilter.update(res);
  return res;
}

bool MapsTracks::saveTrack(GpxFile* track)
{
  if(track == &recordedTrack)
    recordGPXStrm.reset();
  if(track == activeTrack && track->activeWay() && !track->activeWay()->pts.empty()) {
    bool istrack = track->routes.empty() && !track->tracks.empty();
    if(istrack) {
      double t0 = track->activeWay()->pts.front().loc.time;
      track->desc = (t0 > 0 ? (ftimestr("%F", t0*1000) + " | ") : "") + trackSummary;
    }
    else {
      auto parts = splitStr<std::vector>(track->routeMode.c_str(), '-');
      std::string mode = !parts.empty() && !parts[0].empty() ? parts[0] : "direct";
      mode[0] = char(toupper(mode[0]));
      track->desc = mode + " | " + trackSummary;
    }
  }
  SQLiteStmt(app->bkmkDB, "UPDATE tracks SET notes = ? WHERE rowid = ?;").bind(track->desc, track->rowid).exec();
  return saveGPX(track);
}

void MapsTracks::updateTrackMarker(GpxFile* track)
{
  if(!track->loaded && !track->filename.empty() && !loadGPX(track))
    MapsApp::messageBox("File not found", fstring("Error opening %s", track->filename.c_str()), {"OK"});

  Properties props;
  //if(!track->marker.isValid())
  //  track->marker = std::make_unique<TrackMarker>();  //app->map.get(), "layers.track.draw.track");
  if(track->activeWay() && (track->activeWay()->pts.size() > 1 || track->routes.size() > 1)) {
    if(!track->routes.empty())
      track->marker.setTrack(&track->routes.front(), track->routes.size());
    else
      track->marker.setTrack(&track->tracks.front(), track->tracks.size());
    if(!track->style.empty())
      props.set("color", track->style);
    props.set("visible", 1);
  }
  else
    props.set("visible", 0);
  if(track->marker.isValid()) { props.set("track_feature_id", track->marker.featureId); }
  track->marker.setProperties(std::move(props));

  routeEditor->updateMarkers(track);
}

void MapsTracks::showTrack(GpxFile* track, bool show)  //, const char* styling)
{
  for(Waypoint& wp : track->waypoints)
    app->map->markerSetVisible(wp.marker, show);

  for(GpxWay& route : track->routes) {
    for(Waypoint& wp : route.pts) {
      if(wp.marker > 0)
        app->map->markerSetVisible(wp.marker, show);
      if(wp.labelMarker > 0)
        app->map->markerSetVisible(wp.labelMarker, show);
    }
  }
  if(!track->marker.isValid()) {
    if(!show) { return; }
    updateTrackMarker(track);
  }
  bool hasway = track->activeWay() && track->activeWay()->pts.size() > 1;
  track->marker.setProperties({{{"visible", show && hasway ? 1 : 0}}});
}

void MapsTracks::setTrackVisible(GpxFile* track, bool visible)
{
  track->visible = visible;
  if(visible && track->rowid >= 0)
    app->config["tracks"]["visible"].push_back(track->rowid);
  else
    yamlRemove(app->config["tracks"]["visible"], track->rowid);
  // assume recordedTrack is dirty (should we introduce a Track.dirty flag?)
  if(visible && track == &recordedTrack)
    updateTrackMarker(track);
  showTrack(track, visible);  //, "layers.track.draw.track");
  // to handle toggle from quick menu ... general soln to this issue is to use Actions, but there are only
  //   a few cases like this in this app, so we don't bother
  for(Widget* item : tracksContent->select(".listitem")) {
    if(item->node->getIntAttr("__rowid", INT_MAX) == track->rowid)
      static_cast<Button*>(item->selectFirst(".show-btn"))->setChecked(visible);
  }
}

Widget* MapsTracks::createTrackEntry(GpxFile* track)
{
  auto* icon = track == &recordedTrack ? MapsApp::uiIcon("track-recording") : MapsApp::uiIcon("track");
  Button* item = createListItem(icon, track->title.c_str(), track->desc.c_str());
  item->node->setAttr("__rowid", track->rowid);
  item->onClicked = [=](){ populateTrack(track); };
  Widget* container = item->selectFirst(".child-container");

  Button* showBtn = createToolbutton(MapsApp::uiIcon("eye"), "Show");
  showBtn->node->addClass("show-btn");
  showBtn->onClicked = [=](){
    setTrackVisible(track, !track->visible);
    showBtn->setChecked(track->visible);  // toggle in setTrackVisible() only handles non-archived case
  };
  showBtn->setChecked(track->visible);
  container->addWidget(showBtn);

  ColorPicker* colorBtn = createColorPicker(ui->colorPickerMenu, parseColor(track->style, Color::BLUE));
  colorBtn->onColor = [this, track](Color color){
    std::string colorstr = colorToStr(color);
    track->style = colorstr;
    if(track->marker.isValid()) {
      updateTrackMarker(track);
      showTrack(track, track->visible);
    }
    if(track->rowid >= 0)
      SQLiteStmt(app->bkmkDB, "UPDATE tracks SET style = ? WHERE rowid = ?;").bind(colorstr, track->rowid).exec();
  };
  container->addWidget(colorBtn);

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More");
  Menu* overflowMenu = createMenu(Menu::VERT_LEFT, false);
  if(track == &recordedTrack) {  //->rowid >= 0) {
    overflowMenu->addItem("Pause", [this](){ pauseRecordBtn->onClicked(); });
    overflowMenu->addItem("Stop", [this](){ stopRecordBtn->onClicked(); });
  }
  else {
    overflowMenu->addItem(track->archived ? "Unarchive" : "Archive", [=](){
      track->archived = !track->archived;
      std::string q2 = fstring("UPDATE tracks SET archived = %d WHERE rowid = ?;", track->archived ? 1 : 0);
      SQLiteStmt(app->bkmkDB, q2).bind(track->rowid).exec();
      if(track->archived) {
        if(track->visible)
          setTrackVisible(track, false);
        if(!archiveLoaded)
          tracks.remove_if([](const GpxFile& t){ return t.archived; });
        archiveDirty = true;
        populateTrackList();  // update archived count
      }
      else {
        tracksDirty = true;
        app->gui->deleteWidget(item);  // must be last!
      }
    });

    overflowMenu->addItem("Delete", [=](){
      setTrackVisible(track, false);
      SQLiteStmt(app->bkmkDB, "DELETE FROM tracks WHERE rowid = ?").bind(track->rowid).exec();
      // move GPX file to trash and add undelete item
      FSPath fileinfo(track->filename);
      FSPath trashinfo(MapsApp::baseDir, ".trash/" + fileinfo.fileName());
      moveFile(fileinfo, trashinfo);
      ui->addUndeleteItem(track->title, MapsApp::uiIcon("track"), [=](){
        GpxFile restored("", "", trashinfo.path);
        loadGPX(&restored);
        restored.filename.clear();
        tracks.push_back(std::move(restored));
        updateDB(&tracks.back());
        saveTrack(&tracks.back());
        populateTrackList();
      });
      int rowid = track->rowid;
      // must not access track after this point
      tracks.remove_if([rowid](const GpxFile& t){ return t.rowid == rowid; });
      app->gui->deleteWidget(item);
    });
  }
  overflowBtn->setMenu(overflowMenu);
  container->addWidget(overflowBtn);
  return item;
}

void MapsTracks::loadTracks(bool archived)
{
  // order by timestamp for Archived
  const char* query = "SELECT rowid, title, filename, notes, style"  //strftime('%Y-%m-%d', timestamp, 'unixepoch')
      " FROM tracks WHERE archived = ? ORDER BY timestamp;";
  SQLiteStmt(app->bkmkDB, query).bind(archived).exec(
      [&](int rowid, std::string title, std::string filename, std::string desc, std::string style) {
    FSPath fileinfo(filename);
    if(!fileinfo.isAbsolute())
      fileinfo = FSPath(MapsApp::baseDir, filename);
    tracks.emplace_back(title, desc, fileinfo.path, style, rowid, archived);
  });
}

void MapsTracks::populateArchived()
{
  if(!archiveLoaded)
    loadTracks(true);
  else if(!archiveDirty)
    return;
  archiveLoaded = true;
  archiveDirty = false;
  // needed to handle case of archiving an imported track, maybe some other edge cases
  tracks.sort([](const GpxFile& a, const GpxFile& b){ return a.timestamp < b.timestamp; });

  app->gui->deleteContents(archivedContent, ".listitem");
  // tracks is ordered by ascending timestamp, but we want Archived ordered from newest to oldest
  for(auto it = tracks.rbegin(); it != tracks.rend(); ++it) {  //for(GpxFile& track : tracks) {
    if(it->archived)
      archivedContent->addWidget(createTrackEntry(&(*it)));
  }
}

void MapsTracks::populateTrackList()
{
  tracksDirty = false;
  std::vector<std::string> order = tracksContent->getOrder();
  if(order.empty()) {
    for(const auto& key : app->config["tracks"]["list_order"])
      order.push_back(key.Scalar());
  }
  tracksContent->clear();

  if(!recordedTrack.tracks.empty())
    tracksContent->addItem(std::to_string(recordedTrack.rowid), createTrackEntry(&recordedTrack));
  for(GpxFile& track : tracks) {
    if(!track.archived)
      tracksContent->addItem(std::to_string(track.rowid), createTrackEntry(&track));
  }

  int narchived = 0;
  SQLiteStmt(app->bkmkDB, "SELECT COUNT(1) FROM tracks WHERE archived = 1;").onerow(narchived);
  Button* item = createListItem(MapsApp::uiIcon("archive"), "Archived",
      narchived == 1 ? "1 track" : fstring("%d tracks", narchived).c_str());
  item->onClicked = [this](){ ui->showPanel(archivedPanel, true);  populateArchived(); };
  tracksContent->addItem("-1", item);
  tracksContent->setOrder(order);
}

void MapsTracks::viewEntireTrack(GpxFile* track)
{
  if(!track->activeWay() || track->activeWay()->pts.empty()) return;
  auto& locs = track->activeWay()->pts;
  LngLat minLngLat(locs.front().lngLat()), maxLngLat(locs.front().lngLat());
  for(size_t ii = 1; ii < locs.size(); ++ii) {
    Location& loc = locs[ii].loc;
    minLngLat.longitude = std::min(minLngLat.longitude, loc.lng);
    minLngLat.latitude = std::min(minLngLat.latitude, loc.lat);
    maxLngLat.longitude = std::max(maxLngLat.longitude, loc.lng);
    maxLngLat.latitude = std::max(maxLngLat.latitude, loc.lat);
  }
  if(!app->map->lngLatToScreenPosition(minLngLat.longitude, minLngLat.latitude)
      || !app->map->lngLatToScreenPosition(maxLngLat.longitude, maxLngLat.latitude)) {
    app->lookAt(minLngLat, maxLngLat, 17.0f);
  }
}

void MapsTracks::closeActiveTrack()
{
  if(!activeTrack) return;
  app->pluginManager->cancelRequests(PluginManager::ROUTE);
  if(activeTrack != &recordedTrack && activeTrack->marker.isValid())
    activeTrack->marker.setProperties({{{"selected", 0}}});  //setStylePath("layers.track.draw.track");
  if(!activeTrack->visible)
    showTrack(activeTrack, false);
  if(activeTrack->rowid >= 0) {
    if(activeTrack->modified)
      activeTrack->modified = !saveTrack(activeTrack);
    Widget* item = tracksContent->getItem(std::to_string(activeTrack->rowid));
    if(item)
      item->selectFirst(".detail-text")->setText(activeTrack->desc.c_str());
  }
  activeTrack = NULL;
  plotView->setTrack(NULL);
  routeEditor->setTrack(NULL);
}

void MapsTracks::setTrackWidgets(TrackView_t view)
{
  // must hide before showing!
  if(view != TRACK_STATS) { for(Widget* w : statsWidgets) w->setVisible(false); }
  if(view != TRACK_PLOT) { for(Widget* w : plotWidgets) w->setVisible(false); }
  if(view != TRACK_WAYPTS) { for(Widget* w : wayptWidgets) w->setVisible(false); }
  if(view == TRACK_STATS) { for(Widget* w : statsWidgets) w->setVisible(true); }
  if(view == TRACK_PLOT) { for(Widget* w : plotWidgets) w->setVisible(true); }
  if(view == TRACK_WAYPTS) { for(Widget* w : wayptWidgets) w->setVisible(true); }
}

static void updateWayptCount(Widget* w, GpxFile* track)
{
  int n = int(track->waypoints.size());
  w->setText(n == 1 ? "1 waypoint" : fstring("%d waypoints", n).c_str());
}

void MapsTracks::populateTrack(GpxFile* track)  //TrackView_t view)
{
  showTrack(track, true);  // this will ensure track is loaded from GPX
  bool istrack = track->routes.empty() && !track->tracks.empty();
  bool isRecTrack = track == &recordedTrack;
  pauseRecordBtn->setVisible(isRecTrack);
  stopRecordBtn->setVisible(isRecTrack);
  saveCurrLocBtn->setVisible(isRecTrack);
  routeEditor->saveRouteBtn->setVisible(!istrack && track->filename.empty());

  if(activeTrack != track) {
    closeActiveTrack();
    activeTrack = track;
    routeEditor->setTrack(track);
    viewEntireTrack(track);
    if(!isRecTrack)
      activeTrack->marker.setProperties({{{"selected", 1}}});  //track->marker->setStylePath("layers.selected-track.draw.track");
    if(!istrack) {
      if(track->routeMode.empty())
        track->routeMode = "direct";
      if(!wayptWidgets[0]->isVisible())
        setTrackWidgets(TRACK_WAYPTS);
    }
    else if(wayptWidgets[0]->isVisible())
      setTrackWidgets(TRACK_PLOT);
    updateWayptCount(wayptTabLabel, track);
    plotView->setTrack(track);
    trackSpark->darkMode = MapsApp::config["ui"]["theme"].as<std::string>("") != "light";
  }
  plotView->resetZoom();
  updateStats(track);

  // waypoint tab checkmark is shown first, so it is visible when RouteEditor gets VISIBLE event
  if(wayptWidgets[0]->isVisible())
    routeEditor->populate();

  ui->showPanel(trackPanel, true);
  static_cast<TextLabel*>(trackPanel->selectFirst(".panel-title"))->setText(track->title.c_str());
}

static std::string durationToStr(double totsecs)
{
  int hours = int(totsecs/3600);
  int mins = int((totsecs - hours*3600)/60);
  int secs = int(totsecs - hours*3600 - mins*60);
  return fstring("%02d:%02d:%02d", hours, mins, secs);  //fstring("%dh %02dm %02ds", hours, mins, secs);
}

void MapsTracks::setStatsText(const char* selector, std::string str)
{
  Widget* widget = statsContent->selectFirst(selector);
  if(!widget || widget->node->type() != SvgNode::TEXT) return;
  char* value = const_cast<char*>(str.data());
  char* units = strchr(value, ' ');
  // we want to include space in units string
  static_cast<SvgTspan*>(widget->node->selectFirst(".stat-units-tspan"))->setText(units ? units : "");
  if(units) *units = '\0';
  static_cast<SvgTspan*>(widget->node->selectFirst(".stat-value-tspan"))->setText(value);
}

// deriv from 2nd order Savitky-Golay smoothing
static double calcCurrSlope(const std::vector<Waypoint>& locs, int nsteps = 101, double step = 1)
{
  if(locs.size() < 2) { return 0; }
  double d_target = locs.back().dist;
  size_t jj = locs.size() - 2;
  double result = 0;
  for(int kk = 0; kk < nsteps; ++kk) {
    while(jj > 0 && locs[jj].dist > d_target) { --jj; }
    double t = (d_target - locs[jj].dist)/(locs[jj+1].dist - locs[jj].dist);
    if(!(t >= 0)) { t = 0; }  // handle t < 0 and NaN
    double z_val = locs[jj].loc.alt + t*(locs[jj+1].loc.alt - locs[jj].loc.alt);
    result += ((nsteps - 1)/2 - kk) * z_val;
    d_target -= step;
  }
  double n = nsteps;
  return result/(step * n*(n*n - 1)/12);
}

void MapsTracks::updateStats(GpxFile* track)
{
  static const char* notime = u8"\u2014";  // emdash
  static std::vector<Waypoint> nolocs;
  std::vector<Waypoint>& locs = track->activeWay() ? track->activeWay()->pts : nolocs;
  bool isRecording = recordTrack && track == &recordedTrack;
  bool isTrack = track->routes.empty() && !track->tracks.empty();
  double totalTime = locs.empty() ? 0 : locs.back().loc.time - locs.front().loc.time;
  if(isRecording)
    totalTime += (mSecSinceEpoch() - lastTrackPtTime)/1000.0;

  // stats for recorded track are calculated incrementally, processing only new points; recordStats is reset
  //  when recording is started or paused (track can be edited while paused)
  TrackStats stats = isRecording ? recordStats.update(locs)
      : TrackStats(isTrack, track->hasSpeed, speedInvTau).update(locs);
  double movingTime = isTrack ? stats.movingTime : totalTime;
  double trackDist = stats.trackDist, trackAscent = stats.trackAscent, trackDescent = stats.trackDescent;
  double ascentTime = stats.ascentTime, descentTime = stats.descentTime;
  double maxSpeed = stats.maxSpeed, movingTimeGps = stats.movingTimeGps, rawDist = stats.rawDist;
  double currSlope = 0, movingDist = 0;
  currSlope = calcCurrSlope(locs);

  liveStatsRow->setVisible(isRecording);
  nonliveStatsRow->setVisible(!isRecording);

  bool hasTime = !locs.empty() && locs.front().loc.time > 0;  // && istrack?
  statsContent->selectFirst(".track-start-date")->setText(
      hasTime ? ftimestr("%F %H:%M:%S", locs.front().loc.time*1000).c_str() : notime);
  statsContent->selectFirst(".track-end-date")->setText(
      hasTime ? ftimestr("%F %H:%M:%S", locs.back().loc.time*1000).c_str() : notime);

  setStatsText(".track-altitude", app->elevToStr(app->currLocation.alt));

  // m/s -> kph or mph
  setStatsText(".track-speed", MapsApp::speedToStr(currSpeed));

  double slopeDeg = std::atan(currSlope)*180/M_PI;
  setStatsText(".track-slope", fstring(u8"%.*f%% (%.*f\u00B0)",
      std::abs(currSlope) < 0.1 ? 1 : 0, currSlope*100, std::abs(slopeDeg) < 10 ? 1 : 0, slopeDeg));

  float dir = app->currLocation.dir;
  setStatsText(".track-direction", (dir >= 0 && dir <= 360) ? fstring(u8"%.0f\u00B0", dir) : notime);

  auto timeStr = durationToStr(totalTime);
  sparkStats->selectFirst(".spark-time")->setText(timeStr.c_str());
  setStatsText(".track-time", timeStr);
  setStatsText(".track-moving-time", durationToStr(movingTime));

  std::string distStr = MapsApp::distKmToStr(trackDist/1000);
  sparkStats->selectFirst(".spark-dist")->setText(distStr.c_str());
  setStatsText(".track-dist", distStr);

  setStatsText(".track-avg-speed", movingTime > 0 ? MapsApp::speedToStr(trackDist/movingTime) : notime);

  std::string ascentStr = app->elevToStr(trackAscent);
  //sparkStats->selectFirst(".spark-ascent")->setText(("+" + ascentStr).c_str());
  setStatsText(".track-ascent", ascentStr);

  // ascent/descent speed; while recording, use recent values (last vertSpeedWindow seconds) to show current rate
  auto vertSpdStr = [&](double vert, double secs) {
    if(!(secs > 0)) return std::string(notime);
    double v = app->metricUnits ? vert : vert*3.28084;
    return fstring(app->metricUnits ? "%.0f m/h" : "%.0f ft/h", v/(secs/3600));
  };
  setStatsText(".track-ascent-speed", isRecording ? vertSpdStr(stats.recentAscent, stats.recentAscentTime)
      : vertSpdStr(trackAscent, ascentTime));

  std::string descentStr = app->elevToStr(trackDescent);  //app->metricUnits ? fstring("%.0f m", trackDescent) : fstring("%.0f ft", trackDescent*3.28084);
  //sparkStats->selectFirst(".spark-descent")->setText(descentStr.c_str());
  setStatsText(".track-descent", descentStr);

  setStatsText(".track-descent-speed", isRecording ? vertSpdStr(stats.recentDescent, stats.recentDescentTime)
      : vertSpdStr(trackDescent, descentTime));

  // more stats
  setStatsText(".track-raw-dist", MapsApp::distKmToStr(rawDist/1000));
  setStatsText(".track-moving-dist", MapsApp::distKmToStr(movingDist/1000));
  setStatsText(".track-moving-time-gps", movingTimeGps > 0 ? durationToStr(movingTimeGps) : notime);
  setStatsText(".track-max-speed", maxSpeed > 0 ? MapsApp::speedToStr(maxSpeed) : notime);

  trackSummary = (totalTime > 0 ? (timeStr + " | ") : "") + distStr;
  // skip O(n) sparkline rebuild on record timer updates (every second) if no points were added
  if(!isRecording || locs.size() != sparkRecordPts)
    trackSpark->setTrack(locs);
  sparkRecordPts = isRecording ? locs.size() : SIZE_MAX;
  plotView->setHasTime(totalTime > 0);
  plotView->updatePlot(locs, track->waypoints);

  if(isRecording) {
    recordedTrack.desc = "Recording | " + trackSummary;
    Widget* item = tracksContent->getItem(std::to_string(recordedTrack.rowid));
    if(item)
      item->selectFirst(".detail-text")->setText(recordedTrack.desc.c_str());
    // set timer so as to update time as close to second boundary as possible
    int dt = std::max((std::floor(totalTime) + 1 - totalTime)*1000, 10.0);
    recordTimer = app->gui->setTimer(dt, trackPanel, recordTimer, [this](){
      recordTimer = NULL;
      if(activeTrack == &recordedTrack || tracksPanel->isVisible())
        updateStats(&recordedTrack);
      return 0;
    });
  }
}

// update text of Android track recording notification; elapsed time is shown by notification (chronometer)
void MapsTracks::updateNotification()
{
  // NotificationManager drops updates if posted too frequently; when stationary, a point is still added every
  //  minTrackTime, so notification is never stale for long
  Timestamp now = mSecSinceEpoch();
  if(!recordTrack || now - notifyTime < 3000) return;
  notifyTime = now;
  auto& locs = recordedTrack.tracks.back().pts;
  TrackStats stats = recordStats.update(locs);
  std::string text = MapsApp::distKmToStr(stats.trackDist/1000) + u8" | \u2191 "
      + MapsApp::elevToStr(stats.trackAscent) + u8" \u2193 " + MapsApp::elevToStr(-stats.trackDescent);
  // chronometer start time; total time shown in app is approx. now - time of first point
  int64_t startMs = locs.empty() ? lastTrackPtTime : int64_t(locs.front().loc.time*1000);
  app->updateServiceNotification(text.c_str(), startMs);
}

bool MapsTracks::onFeaturePicked(const Tangram::FeaturePickResult* result)
{
  double id;
  if(result->properties->getNumber("track_feature_id", id)) {
    if(activeTrack && activeTrack->marker.featureId == id && trackPanel->isVisible() &&
        !plotView->isEditing() && (plotWidgets[0]->isVisible() || app->tapIsLongPress) && !std::isnan(app->tapLocation.longitude)) {

      if(app->tapIsLongPress) {
        routeEditor->insertWayptAndDrag(app->tapLocation);
        return true;
      }

      if(plotView->selectPointNear(app->tapLocation))
        return true;
    }
    for(GpxFile& track : tracks) {
      if(track.visible && &track != activeTrack && track.marker.featureId == id) {
        populateTrack(&track);
        return true;
      }
    }
  }
  return false;
}

void MapsTracks::onMapEvent(MapEvent_t event)
{
  if(event == MAP_CHANGE) {
    if(activeTrack)
      routeEditor->onMapChange();
  }
  else if(event == LOC_UPDATE) {
    updateLocation(app->currLocation);
  }

  else if(event == MARKER_LONGPRESS) {
    routeEditor->onMarkerLongPress();
  }

  else if(event == MARKER_PICKED) {
    if(app->pickedMarkerId <= 0) return;
    if(app->pickedMarkerId == plotView->hoverMarker()) {
      app->setPickResult(plotView->hoverLoc().lngLat(), "", "");  //activeTrack->title + " waypoint"
      app->pickedMarkerId = 0;
    }
    else {
      if(!activeTrack || !routeEditor->findPickedWaypoint(activeTrack)) {  // navRoute is not in tracks
        for(GpxFile& track : tracks) {
          if(!track.visible || &track == activeTrack) continue;
          if(routeEditor->findPickedWaypoint(&track)) break;
          //if(track.marker->onPicked(app->pickedMarkerId)) {
          //  populateTrack(&track);
          //  break;
          //}
        }
      }
    }
  }
  else if(event == SUSPEND) {
    saveListOrder(app->config["tracks"]["list_order"], tracksContent->getOrder());
    if(activeTrack && activeTrack->modified)
      activeTrack->modified = !saveTrack(activeTrack);
  }
  else if(event == RESUME) {
    if(recordedTrack.visible || activeTrack == &recordedTrack)
      updateTrackMarker(&recordedTrack);  // rebuild marker
    if(activeTrack == &recordedTrack || (!activeTrack && tracksPanel->isVisible()))
      updateStats(&recordedTrack);
  }
}

// if other panels end up needing this, use onMapEvent(PICK_RESULT) instead
bool MapsTracks::onPickResult()
{
  if(!routeEditor->onPickResult())
    return false;
  while(ui->panelHistory.back() != trackPanel && ui->popPanel()) {}
  return true;
}

void MapsTracks::newRoute(std::string mode)
{
  bool measure = mode == "measure";
  std::string dst = app->pickResultName.empty() ? lngLatToStr(app->pickResultCoord) : app->pickResultName;
  Waypoint wp1(app->currLocation.lngLat(), "Start");
  Waypoint wp2(app->pickResultCoord, dst, "", app->pickResultProps);
  double km = lngLatDist(wp1.lngLat(), wp2.lngLat());
  if(mode.empty()) {
    const char* dfltmode = (km < 10 ? "walk" : km < 100 ? "bike" : "drive");
    mode = app->cfg()["tracks"]["routemode"].as<std::string>(dfltmode);
  }
  navRoute = GpxFile();  //removeTrackMarkers(&navRoute);
  navRoute.title = measure ? "Measurement" : "Navigation";
  navRoute.routeMode = measure ? "direct" : mode;
  // clear insert waypoint mode for new route
  routeEditor->setAutoInsert(false);
  // in some cases, we might want back btn to return to place info panel from measure/navigate; this would,
  //  not work currently if user opened place info from measure/navigate; also could make history too deep!
  ui->showPanel(tracksPanel);
  ui->panelToSkip = tracksPanel;
  populateTrack(&navRoute);
  routeEditor->resetHistory();  // navRoute may already have been active track
  routeEditor->toggleRouteEdit(measure);  // should we also show route edit for navigation?
  if(!measure && app->hasLocation && km > 0.01)
    routeEditor->addWaypoint(wp1);  //"Current location"
  routeEditor->addWaypoint(wp2);
}

void MapsTracks::addPlaceActions(Toolbar* tb)
{
  if(activeTrack)
    routeEditor->addPlaceActions(tb, plotView->hoverLoc());
  else {
    Button* routeBtn = createActionbutton(MapsApp::uiIcon("directions"), "Route", true);
    routeBtn->onClicked = [this](){ newRoute(""); };
    Menu* routeBtnMenu = createMenu(Menu::VERT);
    routeBtnMenu->addItem("Walk", MapsApp::uiIcon("walk"), [=](){ newRoute("walk"); });
    routeBtnMenu->addItem("Cycle", MapsApp::uiIcon("bike"), [=](){ newRoute("bike"); });
    routeBtnMenu->addItem("Drive", MapsApp::uiIcon("car"), [=](){ newRoute("drive"); });
//#if PLATFORM_DESKTOP  // autoclose menu doesn't work w/ touch inside ScrollWidget!
//    routeBtnMenu->autoClose = true;
//    routeBtn->setMenu(routeBtnMenu);
//#endif
    setupLongPressMenu(routeBtn, routeBtnMenu);
    tb->addWidget(routeBtn);

    Button* measureBtn = createActionbutton(MapsApp::uiIcon("measure"), "Measure", true);
    measureBtn->onClicked = [this](){ newRoute("measure"); };
    tb->addWidget(measureBtn);
  }
}

void MapsTracks::updateDB(GpxFile* track)
{
  if(track->filename.empty()) {
    FSPath file(MapsApp::baseDir, "tracks/" + toValidFilename(track->title) + ".gpx");
    std::string basepath = file.basePath();
    for(int ii = 1; file.exists(); ++ii)
      file = basepath + fstring(" (%d).gpx", ii);
    track->filename = file.path;
  }
  std::string relpath = FSPath(track->filename).relativeTo(MapsApp::baseDir);
  if(track->rowid < 0) {
    SQLiteStmt(app->bkmkDB, "INSERT INTO tracks (title, style, filename) VALUES (?,?,?);")
        .bind(track->title, track->style, relpath).exec();
    track->rowid = sqlite3_last_insert_rowid(app->bkmkDB);
  }
  else
    SQLiteStmt(app->bkmkDB, "UPDATE tracks SET title = ?, style = ?, filename = ? WHERE rowid = ?;")
        .bind(track->title, track->style, relpath, track->rowid).exec();
  track->loaded = true;
  tracksDirty = true;
}

void MapsTracks::loadTrackGPX(std::unique_ptr<PlatformFile> file)
{
  GpxFile track("", "", file->fsPath());  // set filename as fallback for track title
  loadGPX(&track, file->readAll().data());
  if(track.waypoints.empty() && !track.activeWay()) {
    MapsApp::messageBox("Import error", fstring("Error reading %s", file->fsPath().c_str()), {"OK"});
    return;
  }
  track.filename.clear();  // we will copy to tracks/ folder

  auto saveFn = [this](GpxFile&& gpx) {
    tracks.push_back(std::move(gpx));
    updateDB(&tracks.back());
    populateTrack(&tracks.back());
    saveTrack(&tracks.back());  // save track after updating description with stats
  };

  int ntracks = track.routes.size() + track.tracks.size();
  if(ntracks > 1) {
    int idx = 0;
    for(auto& rte : track.routes) {
      auto title = track.title + " Route " + std::to_string(++idx);
      if(!rte.title.empty()) { title = rte.title + " (" + title + ")"; }
      GpxFile subtrack(title, !rte.desc.empty() ? rte.desc : track.desc, "");
      subtrack.loaded = true;
      subtrack.visible = true;
      subtrack.hasSpeed = track.hasSpeed;
      subtrack.waypoints = track.waypoints;
      subtrack.routes.push_back(rte);
      saveFn(std::move(subtrack));
    }
    idx = 0;
    for(auto& trk : track.tracks) {
      auto title = track.title + " Track " + std::to_string(++idx);
      if(!trk.title.empty()) { title = trk.title + " (" + title + ")"; }
      GpxFile subtrack(title, !trk.desc.empty() ? trk.desc : track.desc, "");
      subtrack.loaded = true;
      subtrack.visible = true;
      subtrack.hasSpeed = track.hasSpeed;
      subtrack.waypoints = track.waypoints;
      subtrack.tracks.push_back(trk);
      saveFn(std::move(subtrack));
    }
    ui->popPanel();  // show the track list
    MapsApp::messageBox("Import GPX", fstring("Imported %d tracks", ntracks), {"OK"});
  }
  else
    saveFn(std::move(track));
}

void MapsTracks::startRecording()
{
  recordTrack = true;
  recordStats = TrackStats(true, false, speedInvTau, vertSpeedWindow);
  motionDetector.reset();  // baroFilter is kept running, so offset has usually converged at start of recording
  app->setServiceState(serviceState(), gpsSamplePeriod, 0);  //minTrackTime*1.1, minTrackDist*1.1);
  std::string timestr = ftimestr("%FT%H.%M.%S");
  FSPath gpxPath(app->baseDir, "tracks/" + timestr + ".gpx");
  recordedTrack = GpxFile(timestr, "Recording", gpxPath.path);
  recordedTrack.loaded = true;
  recordedTrack.modified = true;  // ensure save after adding first point
  recordedTrack.tracks.emplace_back();
  //if(app->hasLocation)
  //  recordedTrack.tracks.back().pts.push_back(app->currLocation);
  recordedTrack.style = "#FF6030";  // use color in marker style instead?
  //recordedTrack.marker = std::make_unique<TrackMarker>();  //app->map.get(), "layers.recording-track.draw.track");
  recordedTrack.marker.setProperties({{{"recording", 1}}});
  tracksDirty = true;
  lastTrackPtTime = mSecSinceEpoch();
  // create GPX file (so track data is safely saved w/o additional user input after tapping record btn)
  updateDB(&recordedTrack);
  //saveTrack(&recordedTrack);
  setTrackVisible(&recordedTrack, true);
  populateTrack(&recordedTrack);
  setTrackWidgets(TRACK_STATS);  // plot isn't very useful until there are enough points
  //editTrackContent->setVisible(true);
  tracksBtn->setIcon(MapsApp::uiIcon("track-recording"));
  recordTrackBtn->setChecked(true);
  app->config["tracks"]["recording"] = recordedTrack.rowid;
  notifyTime = 0;
  updateNotification();  // replace any text from previous recording
}

// currently, we need to create separate widgets for stats and waypoints panels
void MapsTracks::createEditDialog()
{
  TextEdit* editTrackTitle = createTitledTextEdit("Title");
  ColorPicker* editTrackColor = createColorPicker(ui->colorPickerMenu, Color::BLUE);
  editTrackColor->node->setAttribute("box-anchor", "bottom");
  //CheckBox* editTrackCopyCb = createCheckBox("Save as copy", false);
  //editTrackCopyCb->node->setAttribute("box-anchor", "left");
  Widget* editTrackRow = createRow();
  editTrackRow->addWidget(editTrackTitle);
  editTrackRow->addWidget(editTrackColor);
  auto saveTrackFn = [=](bool savecopy){
    auto title = trimStr(editTrackTitle->text());
    bool sametitle = title == activeTrack->title;
    if(activeTrack->rowid < 0)
      saveRoute();
    else if(savecopy) {
      // add entry for original track if making copy
      tracks.emplace_back(activeTrack->title, activeTrack->desc, activeTrack->filename,
          activeTrack->style, activeTrack->rowid, activeTrack->archived);
    }
    activeTrack->title = title;
    activeTrack->style = colorToStr(editTrackColor->color());
    //activeTrack->desc = splitStr<std::vector>(activeTrack->desc + " ", " ").front() + trackSummary;
    updateTrackMarker(activeTrack);  // apply (potentially) new color to markers
    tracksDirty = true;
    Widget* titleWidget = ui->panelHistory.back()->selectFirst(".panel-title");
    if(titleWidget)
      static_cast<TextLabel*>(titleWidget)->setText(activeTrack->title.c_str());
    if(activeTrack->rowid >= 0 || activeTrack == &recordedTrack) {
      if(savecopy) {
        activeTrack->rowid = -1;
        activeTrack->filename.clear();
        if(sametitle)
          activeTrack->title.append(" Copy");
      }
      updateDB(activeTrack);
      activeTrack->modified = !saveTrack(activeTrack);
      plotView->acceptEdits();
    }
    plotView->setEditMode(false);
  };
  //Widget* saveTrackContent = createInlineDialog(
  //    {editTrackRow}, "Save", [=](){ saveTrackFn(false); }, [=](){ plotView->setEditMode(false); });

  editTrackDialog.reset(createInputDialog(
      {editTrackRow}, "Edit Track", "Save", [=](){ saveTrackFn(false); }, [=](){ plotView->setEditMode(false); }));

  Button* saveBtn = static_cast<Button*>(editTrackDialog->selectFirst(".accept-btn"));
  saveBtn->setIcon(uiIcon("save"));
  Button* saveCopyBtn = createToolbutton(uiIcon("save-copy"), "Save copy", true);
  saveCopyBtn->onClicked = [=](){ saveTrackFn(true); editTrackDialog->finish(Dialog::CANCELLED); };
  saveBtn->parent()->containerNode()->addChild(saveCopyBtn->node, saveBtn->node);

  editTrackTitle->onChanged = [=](const char* s){ saveBtn->setEnabled(s[0]); saveCopyBtn->setEnabled(s[0]); };
  editTrackDialog->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SvgGui::VISIBLE) {
      editTrackTitle->setText(activeTrack->title.c_str());
      editTrackColor->setColor(parseColor(activeTrack->style, Color::BLUE));
      //editTrackCopyCb->setChecked(false);
      saveCopyBtn->setVisible(activeTrack != &recordedTrack && activeTrack->rowid >= 0);
      if(!plotWidgets[0]->isVisible())  // keyboard would hide the plot edit toolbar
        gui->setFocused(editTrackTitle, SvgGui::REASON_TAB);
    }
    return false;
  });
}

static Widget* createStatsRow(std::vector<const char*> items)  // const char* title1, const char* class1, const char* title2, const char* class2)
{
  static const char* statBlockProtoSVG = R"(
    <g layout="box" box-anchor="hfill" margin="2 5">
      <!-- rect fill="none" width="150" height="40"/ -->
      <text class="title-text weak" box-anchor="left top" font-size="12"></text>
      <text class="stat-text" box-anchor="left top" margin="15 0 0 6">
        <tspan class="stat-value-tspan" font-size="16"></tspan>
        <tspan class="stat-units-tspan" font-size="13"></tspan>
      </text>
    </g>
  )";
  static std::unique_ptr<SvgNode> statBlockProto;
  if(!statBlockProto)
    statBlockProto.reset(loadSVGFragment(statBlockProtoSVG));

  Widget* row = createRow();
  for(size_t ii = 0; ii+1 < items.size(); ii += 2) {
    Widget* block = new Widget(statBlockProto->clone());
    block->selectFirst(".title-text")->setText(items[ii]);
    block->selectFirst(".stat-text")->node->addClass(items[ii+1]);
    row->addWidget(block);
  }
  return row;
}

void MapsTracks::createStatsContent()
{
  liveStatsRow = createStatsRow({"Altitude", "track-altitude", "Speed", "track-speed",
      "Slope", "track-slope", "Direction", "track-direction"});
  nonliveStatsRow = createStatsRow({"Start", "track-start-date", "End", "track-end-date"});
  statsContent = createColumn({ liveStatsRow, nonliveStatsRow,
      createStatsRow({"Total time", "track-time", "Moving time", "track-moving-time",
                      "Distance", "track-dist", "Moving speed", "track-avg-speed"}),
      createStatsRow({"Ascent", "track-ascent", "Ascent speed", "track-ascent-speed",
                      "Descent", "track-descent", "Descent speed", "track-descent-speed"}) }, "", "", "hfill");
#ifndef NDEBUG
  statsContent->addWidget(createStatsRow({"Moving time (GPS)", "track-moving-time-gps", "Max speed", "track-max-speed",
      "Raw distance", "track-raw-dist", "Moving distance", "track-moving-dist"}));
#endif
  auto* statsContainer = createScrollWidget(statsContent);
  trackContainer->addWidget(statsContainer);
  statsWidgets.push_back(statsContainer);
}

void MapsTracks::createPlotView()
{
  plotView = new TrackPlotView();
  trackContainer->addWidget(plotView);
  plotWidgets.push_back(plotView);

  plotView->onTrackChanged = [this](){
    updateTrackMarker(activeTrack);  // rebuild marker
    updateStats(activeTrack);
  };
  plotView->onSave = [this](){ showModalCentered(editTrackDialog.get(), app->gui); };
  plotView->canEdit = [this](){ return !recordTrack; };

  plotView->onAppend = [this](){
    if(!selectTrackDialog) {
      selectTrackDialog.reset(createSelectDialog("Choose Track", MapsApp::uiIcon("track")));
      selectTrackDialog->onSelected = [this](int idx){
        auto order = tracksContent->getOrder();
        int rowid = std::atoi(order[idx].c_str());
        auto it = std::find_if(tracks.rbegin(), tracks.rend(), [=](const GpxFile& a){ return a.rowid == rowid; });
        GpxWay* way = it != tracks.rend() ? it->activeWay() : NULL;
        if(!way) return;
        auto& locs = activeTrack->activeWay()->pts;
        locs.insert(locs.end(), way->pts.begin(), way->pts.end());
        plotView->trackChanged();
      };
    }

    auto order = tracksContent->getOrder();
    std::vector<std::string> items;
    items.reserve(order.size());
    for(const std::string& idstr : order) {
      int rowid = std::atoi(idstr.c_str());
      auto it = std::find_if(tracks.rbegin(), tracks.rend(), [=](const GpxFile& a){ return a.rowid == rowid; });
      if(it == tracks.rend()) continue;  // shouldn't happen
      items.push_back(it->title);
    }
    selectTrackDialog->addItems(items);
    showModalCentered(selectTrackDialog.get(), MapsApp::gui);
  };
}

void MapsTracks::saveRoute()
{
  if(activeTrack == &navRoute) {
    auto& dest = navRoute.waypoints.back().name;
    tracks.push_back(std::move(navRoute));
    activeTrack = &tracks.back();
    plotView->trackMoved(activeTrack);
    routeEditor->trackMoved(activeTrack);
    activeTrack->title = dest.empty() ? "Route" : "Route to " + dest;
    //activeTrack->desc = ftimestr("%F") + trackSummary;
    activeTrack->filename = "";  //saveRouteFile->text();
    activeTrack->visible = true;
    updateDB(activeTrack);
    populateTrack(activeTrack);
  }
  else if(activeTrack->filename.empty())
    LOGE("Active track has no filename!");
  else
    activeTrack->modified = !saveTrack(activeTrack);
}

void MapsTracks::createRouteEditor()
{
  routeEditor = new RouteEditor(app);
  routeEditor->navRoute = &navRoute;
  routeEditor->onRouteChanged = [this](GpxFile* track){
    plotView->setDirty();
    updateStats(track);
    updateTrackMarker(track);
  };
  routeEditor->onWaypointsChanged = [this](GpxFile* track){ updateWayptCount(wayptTabLabel, track); };
  routeEditor->onShowTrack = [this](GpxFile* track){ populateTrack(track); };
  routeEditor->onSaveRoute = [this](){ saveRoute(); };

  trackOverflow->addItem(routeEditor->showAllWptsItem);
  wayptWidgets.push_back(routeEditor->showAllWptsItem);
  trackContainer->addWidget(routeEditor);
  wayptWidgets.push_back(routeEditor);
  trackToolbar->addWidget(routeEditor->toolbarRow);
  wayptWidgets.push_back(routeEditor->toolbarRow);
}

// routing and map input are handled by RouteEditor
void MapsTracks::addRoute(std::vector<Waypoint>&& route) { routeEditor->addRoute(std::move(route)); }

void MapsTracks::addRouteStep(const char* instr, int rteptidx, const char* turn, const char* street)
{
  routeEditor->addRouteStep(instr, rteptidx, turn, street);
}

void MapsTracks::routePluginError(const char* err) { routeEditor->routePluginError(err); }
bool MapsTracks::tapEvent(LngLat location) { return routeEditor->tapEvent(location); }
void MapsTracks::fingerEvent(int action, LngLat pos) { routeEditor->fingerEvent(action, pos); }
bool MapsTracks::dragAutoPan(double dt) { return routeEditor->dragAutoPan(dt); }

void MapsTracks::createTrackPanel()
{
  trackToolbar = ui->createPanelHeader(MapsApp::uiIcon("track"), "");
  trackOverflow = createMenu(Menu::VERT_LEFT);
  trackContainer = createColumn({}, "", "", "fill");

  createEditDialog();

  pauseRecordBtn = createToolbutton(MapsApp::uiIcon("pause"), "Pause");
  stopRecordBtn = createToolbutton(MapsApp::uiIcon("stop"), "Stop");
  trackToolbar->addWidget(pauseRecordBtn);
  trackToolbar->addWidget(stopRecordBtn);

  pauseRecordBtn->onClicked = [=](){
    recordTrack = !recordTrack;
    recordedTrack.desc = (recordTrack ? "Recording | " : "Paused | ") + trackSummary;
    tracksDirty = true;
    pauseRecordBtn->setChecked(!recordTrack);  // should actually toggle between play and pause icons
    if(!recordTrack && recordGPXStrm && recordGPXStrm->is_open())
      recordGPXStrm->flush();
    if(recordTrack)
      plotView->setEditMode(false);  // hide track editing controls
    recordStats = TrackStats(true, recordedTrack.hasSpeed, speedInvTau, vertSpeedWindow);  // track may be edited while paused
    motionDetector.reset();  // resume counts as moving
    app->setServiceState(recordTrack ? serviceState() : 0, gpsSamplePeriod, 0);  //minTrackTime*1.1, minTrackDist*1.1);
    updateNotification();  // in case app was restarted w/ recording paused
  };

  stopRecordBtn->onClicked = [=](){
    app->gui->removeTimer(recordTimer);
    recordTimer = NULL;
    recordedTrack.desc = ftimestr("%F") + " | " + trackSummary;
    recordedTrack.marker.setProperties({{{"recording", 0}}});
    recordedTrack.modified = !saveTrack(&recordedTrack);
    if(recordTrack)
      app->setServiceState(0);
    if(sensorLog)
      fclose(sensorLog);
    sensorLog = NULL;
    //updateDB(&recordedTrack);
    tracks.push_back(std::move(recordedTrack));
    recordedTrack = GpxFile();
    recordTrack = false;
    tracksDirty = true;
    pauseRecordBtn->setChecked(false);
    tracksBtn->setIcon(MapsApp::uiIcon("track"));
    recordTrackBtn->setChecked(false);
    app->config["tracks"].remove("recording");
    populateTrack(&tracks.back());
  };

  saveCurrLocBtn = trackOverflow->addItem("Save location", [=](){
    //std::string namestr = "Location at " + ftimestr("%H:%M:%S %F");
    std::string namestr = "Location at T+"
        + durationToStr(app->currLocation.time - activeTrack->activeWay()->pts.front().loc.time);
    Waypoint* wpt = routeEditor->addWaypoint({app->currLocation, namestr});
    routeEditor->editWaypoint(activeTrack, *wpt, [this](){ populateTrack(activeTrack); });
  });

  trackPanel = ui->createMapPanel(trackToolbar, NULL, trackContainer);
  trackPanel->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SvgGui::VISIBLE || event->type == SvgGui::INVISIBLE) {
      if(statsWidgets[0]->isVisible()) { for(Widget* w : statsWidgets) w->sdlEvent(gui, event); }
      else if(plotWidgets[0]->isVisible()) { for(Widget* w : plotWidgets) w->sdlEvent(gui, event); }
      else if(wayptWidgets[0]->isVisible()) { for(Widget* w : wayptWidgets) w->sdlEvent(gui, event); }
      if(event->type == SvgGui::INVISIBLE) {
        //editTrackContent->setVisible(false);
        plotView->setEditMode(false);
      }
    }
    else if(event->type == MapsGui::PANEL_CLOSED)
      closeActiveTrack();
    return false;
  });

  // tab bar for switching between stats, plot, and waypoints -- margin="0 0 0 10"
  static const char* sparkStatsSVG = R"(
    <g layout="box" box-anchor="fill">
      <g layout="flex" flex-direction="column" box-anchor="vfill" font-size="13">
        <text class="spark-dist" box-anchor="left"></text>
        <text class="spark-time" box-anchor="left"></text>
      </g>
    </g>
  )";
  sparkStats = new Widget(loadSVGFragment(sparkStatsSVG));

  trackSpark = new TrackSparkline();
  trackSpark->mBounds = Rect::wh(200, 40);  //80);
  trackSpark->node->setAttribute("box-anchor", "hfill");
  trackSpark->setMargins(1, 1);

  wayptTabLabel = new Widget(loadSVGFragment("<g box-anchor='hfill' layout='box'><text font-size='13'></text></g>"));

  Button* statsTabBtn = createToolbutton(uiIcon("sigma"), "Statistics");
  statsTabBtn->node->setAttribute("box-anchor", "hfill");
  statsTabBtn->selectFirst(".toolbutton-content")->addWidget(sparkStats);
  statsTabBtn->node->addClass("checked");
  statsWidgets.push_back(statsTabBtn->selectFirst(".checkmark"));
  statsTabBtn->onClicked = [=](){ setTrackWidgets(TRACK_STATS); };

  Button* plotTabBtn = createToolbutton(NULL, "Plot");  //uiIcon("graph-line")  -- maximize space for plot
  plotTabBtn->node->setAttribute("box-anchor", "hfill");
  plotTabBtn->selectFirst(".toolbutton-content")->addWidget(trackSpark);
  plotTabBtn->node->addClass("checked");
  plotWidgets.push_back(plotTabBtn->selectFirst(".checkmark"));
  plotTabBtn->onClicked = [=](){ setTrackWidgets(TRACK_PLOT); };

  Button* wayptTabBtn = createToolbutton(uiIcon("waypoint"), "Waypoints");
  wayptTabBtn->node->setAttribute("box-anchor", "hfill");
  wayptTabBtn->selectFirst(".toolbutton-content")->addWidget(wayptTabLabel);
  wayptTabBtn->node->addClass("checked");
  wayptWidgets.push_back(wayptTabBtn->selectFirst(".checkmark"));
  wayptTabBtn->onClicked = [=](){ setTrackWidgets(TRACK_WAYPTS); };

  Widget* tabBarRow = createRow({statsTabBtn, plotTabBtn, wayptTabBtn});
  trackContainer->addWidget(tabBarRow);

  // create content for three views
  createStatsContent();
  createPlotView();
  createRouteEditor();
  setTrackWidgets(TRACK_PLOT);

  // bottom of menu ... need icon on edit since menu needs space for checkbox menu items
  Button* editItem = trackOverflow->addItem("Edit", uiIcon("edit"), [=](){
    //showInlineDialogModal(editTrackContent);
    showModalCentered(editTrackDialog.get(), app->gui);
  });
  static_cast<SvgUse*>(editItem->node->selectFirst("use"))->setViewport(Rect::wh(24, 24));

  trackOverflow->addItem("Export", [=](){
    MapsApp::saveFileDialog({{PLATFORM_MOBILE ? "application/gpx+xml" : "GPX file", "gpx"}},
        activeTrack->title, [this](const char* s){ saveGPX(activeTrack, s); });
  });

  // end of toolbar
  Button* trackOverflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More options");
  trackOverflowBtn->setMenu(trackOverflow);
  trackToolbar->addWidget(trackOverflowBtn);
}

void MapsTracks::createTrackListPanel()
{
  Button* drawTrackBtn = createToolbutton(MapsApp::uiIcon("add-track"), "Create Route");
  TextEdit* newTrackTitle = createTitledTextEdit("Title");
  ColorPicker* newTrackColor = createColorPicker(ui->colorPickerMenu, Color::BLUE);
  newTrackColor->node->setAttribute("box-anchor", "bottom");
  Widget* newTrackRow = createRow({newTrackTitle, newTrackColor});

  newTrackDialog.reset(createInputDialog({newTrackRow}, "New Route", "Create", [=](){
    tracks.emplace_back(trimStr(newTrackTitle->text()), "", "", colorToStr(newTrackColor->color()));
    updateDB(&tracks.back());
    populateTrack(&tracks.back());
    routeEditor->toggleRouteEdit(true);
  }));
  newTrackTitle->onChanged = [=](const char* s){ newTrackDialog->selectFirst(".accept-btn")->setEnabled(s[0]); };

  drawTrackBtn->onClicked = [=](){
    newTrackDialog->focusedWidget = NULL;
    showModalCentered(newTrackDialog.get(), app->gui);  //showInlineDialogModal(editContent);
    newTrackTitle->setText(ftimestr("%FT%H.%M.%S").c_str());  //"%Y-%m-%d %HH%M"
    app->gui->setFocused(newTrackTitle, SvgGui::REASON_TAB);
  };

  Button* loadTrackBtn = createToolbutton(MapsApp::uiIcon("open-folder"), "Load Track");
  auto loadTrackFn = [=](std::unique_ptr<PlatformFile> file){ loadTrackGPX(std::move(file)); };
  loadTrackBtn->onClicked = [=](){ MapsApp::openFileDialog({{"GPX files", "gpx"}}, loadTrackFn); };

  recordTrackBtn = createToolbutton(MapsApp::uiIcon("record"), "Record", true);
  recordTrackBtn->onClicked = [=](){
    if(!recordedTrack.tracks.empty())
      populateTrack(&recordedTrack);  // show stats panel for recordedTrack, incl pause and stop buttons
    else
      startRecording();
  };

  tracksContent = new DragDropList;  //createColumn();
  auto tracksTb = ui->createPanelHeader(MapsApp::uiIcon("folder"), "Tracks");
  tracksTb->addWidget(recordTrackBtn);
  tracksTb->addWidget(drawTrackBtn);
  tracksTb->addWidget(loadTrackBtn);
  tracksPanel = ui->createMapPanel(tracksTb, NULL, tracksContent, false);

  tracksPanel->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SvgGui::VISIBLE) {
      if(tracksDirty)
        populateTrackList();
    }
    return false;
  });

  archivedContent = createColumn();
  auto archivedHeader = ui->createPanelHeader(MapsApp::uiIcon("archive"), "Archived Tracks");
  archivedPanel = ui->createMapPanel(archivedHeader, archivedContent, NULL, false);
}

Button* MapsTracks::createPanel()
{
  DB_exec(app->bkmkDB, "CREATE TABLE IF NOT EXISTS tracks(title TEXT, filename TEXT, style TEXT,"
      " notes TEXT, timestamp INTEGER DEFAULT (CAST(strftime('%s') AS INTEGER)), archived INTEGER DEFAULT 0);");

  minTrackDist = app->config["tracks"]["min_distance"].as<double>(0.5);
  minTrackTime = app->config["tracks"]["min_time"].as<double>(5);
  gpsSamplePeriod = app->config["tracks"]["sample_period"].as<float>(1.0f);
  useBaro = app->config["tracks"]["baro_altitude"].as<bool>(true);
  filterStationary = app->config["tracks"]["stationary_filter"].as<bool>(true);
  usePedometer = app->config["tracks"]["pedometer"].as<bool>(true);
  logSensors = app->config["tracks"]["log_sensors"].as<bool>(true);  // for tuning; default off later

  createTrackListPanel();
  createTrackPanel();

  // load tracks for quick menu and for visible tracks
  loadTracks(false);
  const YAML::Node& vistracks = app->config["tracks"]["visible"];
  for(const auto& node : vistracks) {
    int rowid = node.as<int>(-1);
    for(GpxFile& track : tracks) {
      if(track.rowid == rowid) {
        track.visible = true;
        showTrack(&track, true);
        break;
      }
    }
  }

  // main toolbar button ... quick menu - visibility toggle for recent tracks for now
  Menu* tracksMenu = createMenu(Menu::VERT);
  tracksMenu->addHandler([=](SvgGui* gui, SDL_Event* event){
    if(event->type == SvgGui::VISIBLE) {
      int uiWidth = ui->getPanelWidth();
      gui->deleteContents(tracksMenu->selectFirst(".child-container"));
      if(recordTrack) {
        Button* item = createCheckBoxMenuItem("Current track");
        item->onClicked = [this](){ setTrackVisible(&recordedTrack, !recordedTrack.visible); };
        item->setChecked(recordedTrack.visible);
        tracksMenu->addItem(item);
      }
      if(tracksDirty)
        populateTrackList();  // needed to get order
      auto items = tracksContent->getOrder();
      for(size_t ii = 0; ii < (recordTrack ? 9 : 10) && ii < items.size(); ++ii) {
        int rowid = std::atoi(items[ii].c_str());  //stoi() can throw exception!
        auto it = std::find_if(tracks.rbegin(), tracks.rend(), [=](const GpxFile& a){ return a.rowid == rowid; });
        if(it == tracks.rend()) continue;  // shouldn't happen
        GpxFile* track = &(*it);
        Button* item = createCheckBoxMenuItem(track->title.c_str());
        tracksMenu->addItem(item);
        SvgPainter::elideText(static_cast<SvgText*>(item->selectFirst(".title")->node), uiWidth - 100);
        item->onClicked = [=](){ setTrackVisible(track, !track->visible); };
        item->setChecked(track->visible || track == activeTrack);
      }
    }
    return false;
  });

  tracksBtn = ui->createPanelButton(MapsApp::uiIcon("track"), "Tracks", tracksPanel);
  tracksBtn->setMenu(tracksMenu);

  if(const auto& rectrack = app->cfg()["tracks"]["recording"]) {
    int recid = rectrack.as<int>(-1);
    auto it = std::find_if(tracks.begin(), tracks.end(), [&](const GpxFile& t){ return t.rowid == recid; });
    if(it == tracks.end())
      app->config["tracks"].remove("recording");
    else if(it->tracks.empty() || it->tracks.front().pts.empty()) {
      app->config["tracks"].remove("recording");
      // have to wait until window created
      MapsApp::messageBox("Restore track",
          fstring("Error restoring recorded track; please check %s", it->filename.c_str()), {"OK"});
    }
    else {
      recordedTrack = std::move(*it);
      tracks.erase(it);
      setTrackVisible(&recordedTrack, true);  // load GPX and show
      recordedTrack.modified = true;  // ensure save if recording resumed
      recordTrackBtn->setChecked(true);
      pauseRecordBtn->setChecked(true);
      tracksBtn->setIcon(MapsApp::uiIcon("track-recording"));
    }
  }

  return tracksBtn;
}
