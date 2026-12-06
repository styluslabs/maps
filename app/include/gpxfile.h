#pragma once

#include <deque>
#include "mapscomponent.h"
#include "ulib/platformutil.h"

class UniqueMarkerID
{
public:
  MarkerID handle = 0;
  UniqueMarkerID(MarkerID v) : handle(v) {}
  UniqueMarkerID(const UniqueMarkerID& other) : handle(0) {}
  UniqueMarkerID(UniqueMarkerID&& other) : handle(std::exchange(other.handle, 0)) {}
  ~UniqueMarkerID();
  UniqueMarkerID& operator=(UniqueMarkerID&& other) { std::swap(handle, other.handle); return *this; }
  UniqueMarkerID& operator=(const UniqueMarkerID& other) { return *this; }
  //UniqueMarkerID& operator=(MarkerID v) { std::swap(handle, other.handle); return *this; }
  operator MarkerID() const { return handle; }
};

struct Waypoint
{
  Location loc;
  double dist = 0;
  std::string name;
  std::string desc;
  std::string props;
  std::string sym;  // GPX <sym>; for route steps, maneuver keyword (see MapsTracks::addRouteStep) and name = street
  std::string uid;  // id for DragDropList
  UniqueMarkerID marker = 0;
  UniqueMarkerID labelMarker = 0;  // route step label (maneuver icon + street)
  //bool visible = true;  // <extensions><sl:route visible="true" routed="true"/>
  bool routed = true;

  Waypoint(const Location& _loc, const std::string& _name = "", const std::string& _desc = "",
      const std::string& _props = "") : loc(_loc), name(_name), desc(_desc), props(_props) {}
  Waypoint(const LngLat& _r, const std::string& _name = "", const std::string& _desc = "", const std::string& _props = "")
      : loc({0, _r.latitude, _r.longitude, 0, 0, 0, 0, 0, 0, 0}), name(_name), desc(_desc), props(_props) {}
  Waypoint(const Location& _loc, double _dist) : loc(_loc), dist(_dist) {}
  //~Waypoint();
  LngLat lngLat() const { return loc.lngLat(); }
};

struct GpxWay
{
  std::string title;
  std::string desc;
  std::vector<Waypoint> pts;

  GpxWay() {}
  GpxWay(const std::string& _title, const std::string& _desc) : title(_title), desc(_desc) {}
};

// this is pretty ugly - we just shouldn't have a non-copyable object as a member of GpxFile at all
struct TrackMarker
{
  Properties markerProps;
  uint64_t featureId = -1;

  TrackMarker() {}
  TrackMarker(const TrackMarker& other) {}
  TrackMarker(TrackMarker&& other) :
      markerProps(std::move(other.markerProps)), featureId(std::exchange(other.featureId, -1)) {}
  TrackMarker& operator=(TrackMarker&& other)
      { std::swap(markerProps, other.markerProps); std::swap(featureId, other.featureId); return *this; }
  TrackMarker& operator=(const TrackMarker& other) { return *this; }

  ~TrackMarker();
  bool isValid() const { return featureId != uint64_t(-1); }
  void setProperties(Properties&& props, bool replace = false);
  void setTrack(GpxWay* way, size_t nways = 1);
};

struct GpxFile
{
  std::string title;
  std::string desc;
  std::string filename;
  std::string style;
  std::string routeMode;
  TrackMarker marker;

  std::vector<Waypoint> waypoints;
  std::vector<GpxWay> routes;
  std::vector<GpxWay> tracks;

  double timestamp = mSecSinceEpoch()/1000.0;
  int rowid = -1;
  int wayPtSerial = 0;
  bool visible = false;
  bool archived = false;
  bool loaded = false;
  bool modified = false;
  bool hasSpeed = false;

  GpxFile() {}
  GpxFile(const std::string& _title, const std::string& _desc, const std::string& _file,
      const std::string& _style = "", int _rowid = -1, bool _archived = false)
      : title(_title), desc(_desc), filename(_file), style(_style), rowid(_rowid), archived(_archived) {}

  GpxWay* activeWay() { return !routes.empty() ? &routes.back() : !tracks.empty()? &tracks.back() : NULL; }

  std::vector<Waypoint>::iterator findWaypoint(const std::string& uid);
  std::vector<Waypoint>::iterator addWaypoint(Waypoint wpt, const std::string& nextuid = {});
};

// Track statistics (distance, moving time, ascent/descent, ...) for a list of points, calculated
//  incrementally: update() processes only points added since the previous call, so a persistent TrackStats
//  can be kept for a track being recorded.  A fresh TrackStats gives a full calculation.
// - update() returns stats for all points; the last point always counts toward distance (even if within
//  position error of previous counted point), so it is processed provisionally on a copy and only committed
//  once another point is added
// - update() also sets Waypoint::dist and, if !hasSpeed, Location::spd (estimated speed) for each point
// - must be reset (by assigning a fresh TrackStats) if any processed points are modified or removed
// - if windowSecs > 0, recentAscent etc. give ascent/descent over the last windowSecs (relative to time of last
//  point; points must be in time order), for ascent/descent speed while recording
struct TrackStats
{
  // results (meters, seconds, meters/sec)
  double trackDist = 0;  // for tracks, only moves larger than position error are counted
  double rawDist = 0;
  double movingTime = 0;  // tracks only (routes use total time)
  double movingTimeGps = 0;  // time w/ GPS speed > 0.1 m/s (only if hasSpeed)
  double maxSpeed = 0;
  double trackAscent = 0, trackDescent = 0;  // trackDescent <= 0
  double ascentTime = 0, descentTime = 0;
  double recentAscent = 0, recentDescent = 0;  // only if windowSecs > 0
  double recentAscentTime = 0, recentDescentTime = 0;

  // parameters
  bool isTrack = true;  // false for route
  bool hasSpeed = false;  // points have GPS speed (otherwise speed is estimated from position)
  double speedInvTau = 0.5;  // 1/time constant for estimated speed smoothing
  double windowSecs = 0;  // window for recentAscent etc.
  static constexpr double minMovingSpeed = 0.5;  // m/s; limits time counted as moving for each move
  // threshold for vertical steps between two points w/ barometric height (Location::baroalt)
  static constexpr double baroVertErr = 2.5;

  // state for incremental calculation
  size_t nextIdx = 1;  // next point to commit
  size_t prevDistLoc = 0, prevVertLoc = 0;
  size_t extVertLoc = 0;  // extreme of current vertical run (max if climbing, min if descending)
  int vertDir = 0;  // direction of current vertical run (0 before first vertical step)
  double runVert = 0, runTime = 0;  // vertical change and time of steps in current run
  double estSpeed = 0;
  // vertical steps (time of step, vertical change, time for change) within window, if windowSecs > 0
  struct VertStep { double time, vert, dt; };
  std::deque<VertStep> vertSteps;

  TrackStats(bool _isTrack = true, bool _hasSpeed = false, double _speedInvTau = 0.5, double _windowSecs = 0)
      : isTrack(_isTrack), hasSpeed(_hasSpeed), speedInvTau(_speedInvTau), windowSecs(_windowSecs) {}
  TrackStats update(std::vector<Waypoint>& locs);

private:
  void addPoint(std::vector<Waypoint>& locs, size_t ii, bool islast);
  void addVertStep(const std::vector<Waypoint>& locs, size_t from, size_t to, bool partial);
};

// Altitude from barometer fused w/ GPS altitude (see ~/maps/HANDOFF-sensors.md): one-state Kalman filter for
//  the offset between barometric height and altitude, modeled as a random walk (weather); GPS altitude errors are
//  correlated over minutes, so each GPS location only counts as a fraction dt/gpsInterval of an independent
//  measurement w/ noise well above alterr, giving a time constant of ~10 - 15 min for the offset.  Output offset
//  changes in steps of at least outputStep, so altitude is smooth and the offset saved in GPX rarely changes.
//  Deterministic, so it can be replayed from a sensor log.
class BaroAltFilter
{
public:
  // pressure samples must be added in time order (time in seconds since epoch, pressure in hPa)
  void addPressure(double time, double hPa);
  // sets loc.baroalt if pressure is available at loc.time and, once the offset has been initialized from GPS,
  //  replaces loc.alt w/ fused altitude and loc.alterr w/ its std dev; returns true if alt was replaced
  bool update(Location& loc);
  void reset() { *this = BaroAltFilter(); }
  static double pressureToHeight(double hPa) { return 44330*(1 - std::pow(hPa/1013.25, 1/5.255)); }

  // parameters
  double gpsInterval = 30;  // seconds; GPS altitude errors are treated as independent over this time
  double weatherVar = 0.006;  // m^2/s; offset random walk (~8 m / 3 h)
  double minGpsErr = 10;  // meters; min std dev for GPS altitude
  double gpsErrScale = 2;  // GPS altitude std dev = gpsErrScale*alterr
  double maxBaroAge = 10;  // seconds; max time between pressure sample and location
  double maxVertSpeed = 15;  // m/s; faster changes of pressure are treated as jumps (doors, ventilation)
  double maxRejectTime = 120;  // seconds; GPS outliers are accepted (w/ inflated variance) after this time
  double outputStep = 0.5;  // meters

  double offset = 0, offsetVar = -1;  // offsetVar < 0 until initialized from GPS
  double outOffset = NAN;  // offset applied to output

private:
  struct Sample { double time, height; };
  std::deque<Sample> samples;
  double jumpCorr = 0;  // sum of removed pressure jumps
  double prevTime = 0, gpsTime = 0;  // time of last update() and of last accepted GPS location
  double heightAt(double t) const;
};

// Stationary detection for track recording: stationary after pauseDelay w/o any evidence of motion: GPS speed
//  above minSpeed, step detected, distance from anchor (last recorded point) above max(minDist, 2*poserr), or
//  barometric height change from anchor above minVert; moving again as soon as there is evidence (like Strava's
//  GPS auto-pause: pause slowly, resume quickly)
class MotionDetector
{
public:
  void addSteps(double time, int nsteps) { if(nsteps > 0) lastStepTime = std::max(lastStepTime, time); }
  bool update(const Location& loc, const Location& anchor);
  void reset() { *this = MotionDetector(); }

  double pauseDelay = 10;  // seconds
  double minSpeed = 0.5;  // m/s
  double minDist = 20;  // meters
  double minVert = 2;  // meters
  double stepWindow = 5;  // seconds; steps within this time before location count as motion
  double speedWindow = 3;  // seconds; speed counts if above minSpeed for two locations within this time

  bool stationary = false;
private:
  double lastMoveTime = -1;  // < 0 until first update
  double lastFastTime = -1E10;  // last location w/ speed > minSpeed
  double lastStepTime = -1E10;
};

namespace pugi { class xml_node; }
// baroOffset: if not NULL, offset between alt and baroalt last written (NaN if none), updated by saveWaypoint;
//  offset is only written when changed (as <sl:baro off=""/>), so state must be kept for consecutive points
void saveWaypoint(pugi::xml_node trkpt, const Waypoint& wpt, bool savespd = false, bool savedist = false,
    double* baroOffset = NULL);
bool loadGPX(GpxFile* track, const char* gpxSrc = NULL);
bool saveGPX(GpxFile* track, const char* filename = NULL);
std::vector<Waypoint> decodePolylineStr(const std::string& encoded, double precision = 1E6);
