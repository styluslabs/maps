#include "gpxfile.h"
#include "pugixml.hpp"
#include "ulib/stringutil.h"
#include "ulib/fileutil.h"
#include "util.h"
#include <iomanip>  // std::get_time


std::vector<Waypoint>::iterator GpxFile::findWaypoint(const std::string& uid)
{
  auto it = waypoints.begin();
  while(it != waypoints.end() && it->uid != uid) { ++it; }
  return it;
}

std::vector<Waypoint>::iterator GpxFile::addWaypoint(Waypoint wpt, const std::string& nextuid)
{
  modified = true;
  wpt.uid = std::to_string(++wayPtSerial);
  return waypoints.insert(nextuid.empty() ? waypoints.end() : findWaypoint(nextuid), wpt);
}

static double parseGpxTime(const char* s)
{
  if(!s || !s[0]) return 0;
  std::tm tmb;
  std::stringstream(s) >> std::get_time(&tmb, "%Y-%m-%dT%TZ");  //2023-03-31T20:19:15Z
  return timegm(&tmb);  //mktime(&tmb);
}

// https://www.topografix.com/GPX/1/1/ , https://www.topografix.com/gpx_manual.asp
// https://github.com/tkrajina/gpxpy/blob/dev/test_files/gpx1.0_with_all_fields.gpx
static Waypoint loadWaypoint(const pugi::xml_node& trkpt)
{
  double lat = trkpt.attribute("lat").as_double();
  double lng = trkpt.attribute("lon").as_double();
  double ele = atof(trkpt.child_value("ele"));
  // https://www.topografix.com/gpx_manual.asp#speed and used in actual GPX files
  float speed = atof(trkpt.child_value("speed"));
  float course = atof(trkpt.child_value("course"));
  double time = parseGpxTime(trkpt.child_value("time"));
  Waypoint wpt({time, lat, lng, 0, ele, 0, course, 0, speed, 0}, trkpt.child_value("name"), trkpt.child_value("desc"));
  wpt.sym = trkpt.child_value("sym");
  pugi::xml_node extnode = trkpt.child("extensions");
  if(extnode) {
    //wpt.visible = extnode.attribute("visible").as_bool(wpt.visible);
    pugi::xml_node slroute = extnode.child("sl:route");
    if(slroute) {
      wpt.routed = slroute.attribute("routed").as_bool(wpt.routed);
      wpt.dist = slroute.attribute("dist").as_double(wpt.dist);
    }
    pugi::xml_node slprops = extnode.child("sl:props");
    if(slprops)
      wpt.props = slprops.child_value();
  }
  return wpt;
}

bool loadGPX(GpxFile* track, const char* gpxSrc)
{
  pugi::xml_document doc;
  if(gpxSrc)
    doc.load_string(gpxSrc);
  else
    doc.load_file(track->filename.c_str());
  pugi::xml_node gpx = doc.child("gpx");
  if(!gpx)
    return false;
  // we were previously writing name and desc to <gpx> instead of proper location of <gpx><metadata>
  const char* gpxname = gpx.child_value("name");
  const char* gpxdesc = gpx.child_value("desc");
  double gpxtime = 0;
  pugi::xml_node metadata = gpx.child("metadata");
  if(metadata) {
    gpxname = metadata.child_value("name");
    gpxdesc = metadata.child_value("desc");
    gpxtime = parseGpxTime(metadata.child_value("time"));
  }
  if(gpxtime > 0) track->timestamp = gpxtime;
  pugi::xml_node extnode = metadata.child("extensions").child("sl:gpx");
  if(!extnode)
    extnode = gpx.child("extensions").child("sl:gpx");
  if(extnode && track->style.empty())
    track->style = extnode.attribute("style").as_string();

  pugi::xml_node wpt = gpx.child("wpt");
  while(wpt) {
    track->addWaypoint(loadWaypoint(wpt));
    wpt = wpt.next_sibling("wpt");
  }

  pugi::xml_node rte = gpx.child("rte");
  while(rte) {
    int rtestep = -1;
    double ttot = 0;
    track->routes.emplace_back(rte.child_value("name"), rte.child_value("desc"));
    //if(track->routeMode.empty())
    track->routeMode = rte.child_value("type");
    pugi::xml_node rtept = rte.child("rtept");
    while(rtept) {
      track->routes.back().pts.push_back(loadWaypoint(rtept));

      // handle openrouteservice extensions (other common/useful extensions to be added later)
      pugi::xml_node extnode = rtept.child("extensions");
      if(extnode) {
        const char* stepstr = extnode.child_value("step");
        const char* durstr = extnode.child_value("duration");
        if(stepstr[0] && durstr[0]) {
          int step = atoi(stepstr);
          track->routes.back().pts.back().loc.time = ttot;
          if(step > rtestep)
            ttot += atof(durstr);
          rtestep = step;
        }
      }

      rtept = rtept.next_sibling("rtept");
    }
    rte = rte.next_sibling("rte");
  }

  pugi::xml_node trk = gpx.child("trk");
  //if(!trk) logMsg("Error loading %s\n", gpxfile);
  while(trk) {
    track->tracks.emplace_back(trk.child_value("name"), trk.child_value("desc"));
    pugi::xml_node trkseg = trk.child("trkseg");
    while(trkseg) {
      //std::vector<LngLat> track;
      pugi::xml_node trkpt = trkseg.child("trkpt");
      double baroOffset = NAN;  // only written when changed, see saveWaypoint()
      while(trkpt) {
        Waypoint pt1 = loadWaypoint(trkpt);
        pugi::xml_node slbaro = trkpt.child("extensions").child("sl:baro");
        if(slbaro)
          baroOffset = slbaro.attribute("off").as_double(NAN);
        pt1.loc.baroalt = pt1.loc.alt - baroOffset;  // NaN if no offset
        //if(!track->tracks.back().pts.empty()) {
        //  auto& pt0 = track->tracks.back().pts.back();
        //  pt1.dist = pt0.dist + 1000*lngLatDist(pt1.lngLat(), pt0.lngLat());
        //  if(pt1.loc.time > 0)
        //    pt1.loc.spd = (pt1.dist - pt0.dist)/(pt1.loc.time - pt0.loc.time);
        //}
        track->tracks.back().pts.push_back(pt1);
        if(pt1.loc.spd > 0) track->hasSpeed = true;
        trkpt = trkpt.next_sibling("trkpt");
      }
      trkseg = trkseg.next_sibling("trkseg");
    }
    trk = trk.next_sibling("trk");
  }
  // values set in UI (and stored in DB) takes precedence
  if(track->title.empty()) track->title = gpxname;
  if(track->title.empty() && !track->routes.empty()) track->title = track->routes[0].title;
  if(track->title.empty() && !track->tracks.empty()) track->title = track->tracks[0].title;
  if(track->title.empty()) track->title = FSPath(track->filename).baseName();
  if(track->desc.empty()) track->desc = gpxdesc;
  if(track->desc.empty() && !track->routes.empty()) track->desc = track->routes[0].desc;
  if(track->desc.empty() && !track->tracks.empty()) track->desc = track->tracks[0].desc;
  track->loaded = true;
  track->modified = false;
  return true;
}

static std::string saveGpxTime(double time)
{
  char timebuf[256];
  time_t t = time_t(time);
  strftime(timebuf, sizeof(timebuf), "%FT%TZ", gmtime(&t));
  return std::string(timebuf);
}

void saveWaypoint(pugi::xml_node trkpt, const Waypoint& wpt, bool savespd, bool savedist, double* baroOffset)
{
  trkpt.append_attribute("lat").set_value(fstring("%.7f", wpt.loc.lat).c_str());
  trkpt.append_attribute("lon").set_value(fstring("%.7f", wpt.loc.lng).c_str());
  // missing altitude is read back as 0, so not a problem to skip an actual ele == 0 point
  if(wpt.loc.alt != 0)
    trkpt.append_child("ele").append_child(pugi::node_pcdata).set_value(fstring("%.1f", wpt.loc.alt).c_str());
  if(savespd && wpt.loc.spd > 0)
    trkpt.append_child("speed").append_child(pugi::node_pcdata).set_value(fstring("%.2f", wpt.loc.spd).c_str());
  if(wpt.loc.time > 0)
    trkpt.append_child("time").append_child(pugi::node_pcdata).set_value(saveGpxTime(wpt.loc.time).c_str());
  if(!wpt.name.empty())
    trkpt.append_child("name").append_child(pugi::node_pcdata).set_value(wpt.name.c_str());
  if(!wpt.desc.empty())
    trkpt.append_child("desc").append_child(pugi::node_pcdata).set_value(wpt.desc.c_str());
  if(!wpt.sym.empty())  // GPX schema order: name, cmt, desc, src, link, sym, type
    trkpt.append_child("sym").append_child(pugi::node_pcdata).set_value(wpt.sym.c_str());

  savedist = savedist && wpt.dist > 0;
  // baroalt = ele - offset w/ error <= 0.1 m (rounding of ele and offset)
  double baroOff = std::round(10*(wpt.loc.alt - wpt.loc.baroalt))/10;
  bool savebaro = baroOffset && !(baroOff == *baroOffset || (std::isnan(baroOff) && std::isnan(*baroOffset)));
  if(!wpt.routed || !wpt.props.empty() || savedist || savebaro) {
    pugi::xml_node extnode = trkpt.append_child("extensions");
    if(savebaro) {
      extnode.append_child("sl:baro").append_attribute("off").set_value(
          std::isnan(baroOff) ? "nan" : fstring("%.1f", baroOff).c_str());
      *baroOffset = baroOff;
    }
    if(!wpt.routed || savedist) {
      pugi::xml_node rtenote = extnode.append_child("sl:route");
      if(!wpt.routed) { rtenote.append_attribute("routed").set_value(wpt.routed); }
      if(savedist) { rtenote.append_attribute("dist").set_value(wpt.dist); }
    }
    if(!wpt.props.empty())
      extnode.append_child("sl:props").append_child(pugi::node_pcdata).set_value(wpt.props.c_str());
  }
}

bool saveGPX(GpxFile* track, const char* filename)
{
  // saving track
  pugi::xml_document doc;
  pugi::xml_node gpx = doc.append_child("gpx");
  gpx.append_attribute("version").set_value("1.1");
  gpx.append_attribute("creator").set_value("Ascend Maps");
  gpx.append_attribute("xmlns").set_value("http://www.topografix.com/GPX/1/1");
  gpx.append_attribute("xmlns:sl").set_value("http://www.styluslabs.com/xmlns/sl");
  pugi::xml_node metadata = gpx.append_child("metadata");
  metadata.append_child("name").append_child(pugi::node_pcdata).set_value(track->title.c_str());
  metadata.append_child("desc").append_child(pugi::node_pcdata).set_value(track->desc.c_str());
  if(track->timestamp > 0)
    metadata.append_child("time").append_child(pugi::node_pcdata).set_value(saveGpxTime(track->timestamp).c_str());
  if(!track->style.empty()) {
    pugi::xml_node extnode = metadata.append_child("extensions").append_child("sl:gpx");
    extnode.append_attribute("style").set_value(track->style.c_str());
  }

  for(const Waypoint& wpt : track->waypoints)
    saveWaypoint(gpx.append_child("wpt"), wpt, false, true);

  for(const GpxWay& route : track->routes) {
    pugi::xml_node rte = gpx.append_child("rte");
    rte.append_child("name").append_child(pugi::node_pcdata).set_value(route.title.c_str());
    rte.append_child("desc").append_child(pugi::node_pcdata).set_value(route.desc.c_str());
    rte.append_child("type").append_child(pugi::node_pcdata).set_value(track->routeMode.c_str());
    for(const Waypoint& wpt : route.pts)
      saveWaypoint(rte.append_child("rtept"), wpt);
  }

  for(const GpxWay& t : track->tracks) {
    pugi::xml_node trk = gpx.append_child("trk");
    trk.append_child("name").append_child(pugi::node_pcdata).set_value(t.title.c_str());
    trk.append_child("desc").append_child(pugi::node_pcdata).set_value(t.desc.c_str());
    pugi::xml_node seg = trk.append_child("trkseg");
    double baroOffset = NAN;
    for(const Waypoint& wpt : t.pts)
      saveWaypoint(seg.append_child("trkpt"), wpt, track->hasSpeed, false, &baroOffset);
  }
  return doc.save_file(filename ? filename : track->filename.c_str(), "  ");
}

// decode encoded polyline, used by Valhalla, Google, etc.
// - https://github.com/valhalla/valhalla/blob/master/docs/docs/decoding.md - Valhalla uses 1E6 precision
// - https://developers.google.com/maps/documentation/utilities/polylinealgorithm - Google uses 1E5 precision
std::vector<Waypoint> decodePolylineStr(const std::string& encoded, double precision)
{
  const double invprec = 1/precision;
  size_t i = 0;     // what byte are we looking at

  // Handy lambda to turn a few bytes of an encoded string into an integer
  auto deserialize = [&encoded, &i](const int previous) {
    // Grab each 5 bits and mask it in where it belongs using the shift
    int byte, shift = 0, result = 0;
    do {
      byte = static_cast<int>(encoded[i++]) - 63;
      result |= (byte & 0x1f) << shift;
      shift += 5;
    } while (byte >= 0x20);
    // Undo the left shift from above or the bit flipping and add to previous since it's an offset
    return previous + (result & 1 ? ~(result >> 1) : (result >> 1));
  };

  // Iterate over all characters in the encoded string
  std::vector<Waypoint> shape;
  int lon = 0, lat = 0;
  while (i < encoded.length()) {
    lat = deserialize(lat);
    lon = deserialize(lon);
    shape.emplace_back(LngLat(lon*invprec, lat*invprec));
  }
  return shape;
}

// vertical change from b to a: barometric height if both points have it, since changes in alt then include
//  corrections of the barometric level (offset) from GPS
static double vertDiff(const Location& a, const Location& b)
{
  return std::isnan(a.baroalt) || std::isnan(b.baroalt) ? a.alt - b.alt : a.baroalt - b.baroalt;
}

// threshold for vertical steps from b to a
static double vertErr(const Location& a, const Location& b)
{
  if(!std::isnan(a.baroalt) && !std::isnan(b.baroalt))
    return TrackStats::baroVertErr;
  double verterr = a.alterr + b.alterr;
  return verterr > 0 ? verterr : 20;
}

// this was the loop body of the original single pass calculation in MapsTracks::updateStats()
void TrackStats::addPoint(std::vector<Waypoint>& locs, size_t ii, bool islast)
{
  Location& loc = locs[ii].loc;
  double dt = loc.time - locs[ii-1].loc.time;
  double dist = 1000*lngLatDist(loc.lngLat(), locs[prevDistLoc].lngLat());  //prev.lngLat()
  double disterr = loc.poserr + locs[prevDistLoc].loc.poserr;
  double vert = vertDiff(loc, locs[prevVertLoc].loc);
  double verterr = vertErr(loc, locs[prevVertLoc].loc);

  // if !hasSpeed, loc.spd is our estimate (set below), so result would depend on previous calculations
  if(hasSpeed && loc.spd > 0.1f)
    movingTimeGps += dt;

  rawDist += 1000*lngLatDist(loc.lngLat(), locs[ii-1].lngLat());
  disterr = disterr > 0 ? disterr : 10;
  if(!isTrack)
    trackDist = rawDist;
  else if(dist > disterr/2 || islast) {  // be more generous with distance than vert
    double tdist = loc.time - locs[prevDistLoc].loc.time;
    trackDist += dist;
    // limit time for move to time at minMovingSpeed (but at least 10 s) to exclude stops; a fixed 10 s limit
    //  undercounted slow movement w/ large position error
    movingTime += std::min(tdist, std::max(10.0, dist/minMovingSpeed));

    if(!hasSpeed) {
      double a = std::exp(-dt*speedInvTau);
      estSpeed = a*estSpeed + (1-a)*dist/tdist;
    }
    prevDistLoc = ii;
  }
  locs[ii].dist = trackDist;
  if(!hasSpeed)
    loc.spd = estSpeed;
  maxSpeed = std::max(double(loc.spd), maxSpeed);

  if(vertDir != 0 && vertDiff(loc, locs[extVertLoc].loc)*vertDir > 0)
    extVertLoc = ii;
  if(std::abs(vert) > verterr) {
    if(vert*vertDir < 0) {
      // direction reversed: count rest of run up to its extreme and measure new step from the extreme, so that
      //  up to verterr isn't lost at each end of every climb and descent
      if(extVertLoc != prevVertLoc)
        addVertStep(locs, prevVertLoc, extVertLoc, true);
      runVert = runTime = 0;
      prevVertLoc = extVertLoc;
    }
    addVertStep(locs, prevVertLoc, ii, false);
    vertDir = vert > 0 ? 1 : -1;
    prevVertLoc = extVertLoc = ii;
  }
}

// count vertical change from point `from` to point `to`; partial step (rest of run up to extreme, smaller than
//  threshold) is assumed to have same rate as rest of run, so e.g. a stop at top of a climb isn't counted
void TrackStats::addVertStep(const std::vector<Waypoint>& locs, size_t from, size_t to, bool partial)
{
  const Location& loc = locs[to].loc;
  double vert = vertDiff(loc, locs[from].loc);
  double vertdt = 0;
  if(partial)
    vertdt = runVert != 0 ? vert*runTime/runVert : 0;
  else {
    double verterr = vertErr(loc, locs[from].loc);
    // TODO: this only excludes flat section at start of step; flat sections and stops within step are counted, so
    //  ascent/descent speed is ~25% low vs. DEM-based climbing time for some tracks (see ~/maps/testdata)
    for(size_t jj = from; jj < to; ++jj) {
      // idea here is to try to exclude flat sections
      if(std::abs(vertDiff(loc, locs[jj+1].loc)) <= verterr) {
        vertdt = loc.time - locs[jj].loc.time;
        break;
      }
    }
    runVert += vert;
    runTime += vertdt;
  }
  trackAscent += std::max(0.0, vert);
  trackDescent += std::min(0.0, vert);
  ascentTime += vert > 0 ? vertdt : 0;
  descentTime += vert < 0 ? vertdt : 0;
  if(windowSecs > 0)
    vertSteps.push_back({loc.time, vert, vertdt});
}

TrackStats TrackStats::update(std::vector<Waypoint>& locs)
{
  if(!locs.empty()) locs.front().dist = 0;
  // commit all but last point
  for(; nextIdx + 1 < locs.size(); ++nextIdx)
    addPoint(locs, nextIdx, false);
  double tmin = locs.empty() ? 0 : locs.back().loc.time - windowSecs;
  // committed steps outside window can be discarded since window only moves forward (assuming time order)
  while(!vertSteps.empty() && vertSteps.front().time <= tmin)
    vertSteps.pop_front();
  TrackStats res = *this;
  if(locs.size() > 1) {
    res.addPoint(locs, locs.size() - 1, true);
    // include current run up to its extreme
    if(res.vertDir != 0 && res.extVertLoc != res.prevVertLoc)
      res.addVertStep(locs, res.prevVertLoc, res.extVertLoc, true);
  }
  for(const VertStep& step : res.vertSteps) {
    // only count the part of step (vertical change over step.dt ending at step.time) inside window
    if(step.time <= tmin) continue;  // possible for current run (added above)
    double f = step.dt > step.time - tmin ? (step.time - tmin)/step.dt : 1;
    res.recentAscent += f*std::max(0.0, step.vert);
    res.recentDescent += f*std::min(0.0, step.vert);
    res.recentAscentTime += step.vert > 0 ? f*step.dt : 0;
    res.recentDescentTime += step.vert < 0 ? f*step.dt : 0;
  }
  return res;
}

// BaroAltFilter

void BaroAltFilter::addPressure(double time, double hPa)
{
  if(!(hPa > 0)) return;
  double h = pressureToHeight(hPa);
  if(!samples.empty()) {
    const Sample& prev = samples.back();
    if(time <= prev.time) return;
    double dh = h + jumpCorr - prev.height;
    if(std::abs(dh) > maxVertSpeed*std::max(1.0, time - prev.time))
      jumpCorr -= dh;
  }
  samples.push_back({time, h + jumpCorr});
  // 2*maxBaroAge is enough for interpolation at location times, which lag pressure by at most a few seconds
  while(samples.size() > 2 && samples.front().time < time - 2*maxBaroAge)
    samples.pop_front();
}

// barometric height at time t, interpolated, or NaN if no sample within maxBaroAge
double BaroAltFilter::heightAt(double t) const
{
  if(samples.empty()) return NAN;
  if(t >= samples.back().time)
    return t - samples.back().time <= maxBaroAge ? samples.back().height : NAN;
  if(t <= samples.front().time)
    return samples.front().time - t <= maxBaroAge ? samples.front().height : NAN;
  size_t ii = 1;
  while(samples[ii].time < t) ++ii;
  const Sample& a = samples[ii-1];
  const Sample& b = samples[ii];
  return a.height + (b.height - a.height)*(t - a.time)/(b.time - a.time);
}

bool BaroAltFilter::update(Location& loc)
{
  double hb = heightAt(loc.time);
  if(std::isnan(hb)) return false;
  loc.baroalt = hb;
  if(offsetVar >= 0)
    offsetVar += weatherVar*std::max(0.0, loc.time - prevTime);
  prevTime = loc.time;
  // alterr <= 0 if not available (Android: 0, iOS: < 0)
  if(loc.alterr > 0) {
    double gpsVar = std::pow(std::max(minGpsErr, gpsErrScale*loc.alterr), 2);
    double resid = loc.alt - hb - offset;
    double dt = loc.time - gpsTime;
    if(offsetVar < 0) {
      offset = loc.alt - hb;
      offsetVar = gpsVar;
      gpsTime = loc.time;
    }
    else if(resid*resid > 9*(offsetVar + gpsVar) && dt < maxRejectTime) {}  // outlier
    else if(dt > 0) {
      if(dt >= maxRejectTime)  // offset is probably wrong (e.g. pressure jump not detected), so trust GPS more
        offsetVar = std::max(offsetVar, resid*resid);
      // location counts as fraction dt/gpsInterval of an independent measurement
      double k = offsetVar/(offsetVar + gpsVar*gpsInterval/std::min(dt, gpsInterval));
      offset += k*resid;
      offsetVar *= (1 - k);
      gpsTime = loc.time;
    }
  }
  if(offsetVar < 0) return false;
  if(std::isnan(outOffset) || std::abs(offset - outOffset) >= outputStep)
    outOffset = offset;
  loc.alt = hb + outOffset;
  loc.alterr = std::sqrt(offsetVar);
  return true;
}

// MotionDetector

bool MotionDetector::update(const Location& loc, const Location& anchor)
{
  double dist = 1000*lngLatDist(loc.lngLat(), anchor.lngLat());
  bool moving = lastMoveTime < 0  // first location
      || (loc.spd > minSpeed && loc.time - lastFastTime <= speedWindow)  // ignore single speed outliers
      || loc.time - lastStepTime <= stepWindow
      || dist > std::max(minDist, 2.0*loc.poserr)
      || std::abs(loc.baroalt - anchor.baroalt) > minVert;  // false if either is NaN
  if(loc.spd > minSpeed)  // false for NaN (no speed) and negative (iOS: invalid)
    lastFastTime = loc.time;
  if(moving)
    lastMoveTime = loc.time;
  stationary = loc.time - lastMoveTime >= pauseDelay;
  return stationary;
}

#ifndef GPXFILE_STANDALONE
// Tangram stores marker coords normalized to marker extent (max of bbox width, height) and line width is in
//  same coords, so for large marker (e.g. route), width becomes too small (passed as round(float * 4096))
//  and gets rounded to zero, so marker isn't drawn.  For even larger markers, use of floats instead of
//  doubles could become an issue.
// This is a known issue: github.com/tangrams/tangram-es/issues/994 , issues/1655 , issues/1463
// Previously, we split large polyline markers into multiple markers (code removed 24 Aug 2024)
// We now use ClientDataSource since this allows tracks to be treated as regular map features and so work
//  with 3D terrain and have multiple styles (for direction indicators)
// Modifying Tangram to support arbitrarily large markers (e.g. by splitting into multiple polylines) looked
//  like it would be messy

#include "mapsapp.h"

UniqueMarkerID::~UniqueMarkerID()
{
  if(handle > 0)
    MapsApp::inst->map->markerRemove(handle);
}

void TrackMarker::setProperties(Properties&& props, bool replace)
{
  if(replace)
    markerProps = std::move(props);
  else {
    for(auto& item : props.items())
      markerProps.setValue(item.key, item.value);
  }
  MapsApp::inst->tracksDataSource->setProperties(featureId, Properties(markerProps));
  MapsApp::inst->tracksDataSource->clearData();  // this just increments generation counter
  MapsApp::inst->platform->requestRender();  // move into ClientDataSource?
}

void TrackMarker::setTrack(GpxWay* way, size_t nways)
{
  Tangram::ClientDataSource::PolylineBuilder builder;
  for(size_t jj = 0; jj < nways; ++jj) {
    builder.beginPolyline(way->pts.size());
    for(const Waypoint& wp : way->pts)
      builder.addPoint(wp.lngLat());
    ++way;
  }
  featureId = MapsApp::inst->tracksDataSource->addPolylineFeature(
      Properties(markerProps), std::move(builder), featureId);
  MapsApp::inst->tracksDataSource->generateTiles();
  MapsApp::inst->platform->requestRender();  // move into ClientDataSource?
}

//TrackMarker::TrackMarker() { markerProps.set("visible", 1); }
TrackMarker::~TrackMarker()
{
  if(!isValid()) { return; }
  // remove track by setting to empty geometry
  Tangram::ClientDataSource::PolylineBuilder builder;
  MapsApp::inst->tracksDataSource->addPolylineFeature(Properties(), std::move(builder), featureId);
}

#endif  // GPXFILE_STANDALONE
