#pragma once

#include <list>
#include "mapscomponent.h"
#include "gpxfile.h"
#include "ulib/fileutil.h"

class TrackPlotView;
class RouteEditor;
class TrackSparkline;
class PlatformFile;
struct Timer;

class MapsTracks : public MapsComponent {
public:
  using MapsComponent::MapsComponent;
  Button* createPanel();
  void addPlaceActions(Toolbar* tb);
  void updateLocation(const Location& loc);
  // sensors for track recording (pressure in hPa, nsteps = number of steps detected up to time)
  void updatePressure(double time, double hPa);  // barometer is used whenever location is on, not only recording
  void updateSteps(double time, int nsteps);
  void logLocation(const Location& loc);  // raw location to sensor log
  Location fuseLocation(const Location& loc);  // altitude from barometer (if available)
  void onMapEvent(MapEvent_t event);
  void addRoute(std::vector<Waypoint>&& route);
  // route step at route pt rteptidx; turn = maneuver keyword: start, continue, slight_left, left, sharp_left,
  //  keep_left, slight_right, right, sharp_right, keep_right, uturn, roundabout, arrive; street, turn optional; if
  //  instr is empty, it's generated from turn and street
  void addRouteStep(const char* instr, int rteptidx, const char* turn = "", const char* street = "");
  bool onPickResult();
  bool tapEvent(LngLat location);
  void fingerEvent(int action, LngLat pos);
  bool dragAutoPan(double dt);
  void routePluginError(const char* err);
  bool onFeaturePicked(const Tangram::FeaturePickResult* result);
  void loadTrackGPX(std::unique_ptr<PlatformFile> file);

  Widget* tracksPanel = NULL;

  std::list<GpxFile> tracks;
  GpxFile recordedTrack;
  GpxFile navRoute;
  GpxFile* activeTrack = NULL;
  bool recordTrack = false;

  double currSpeed = 0;
  double speedInvTau = 0.5;
  double minTrackDist = 2;  // meters
  double minTrackTime = 5;  // seconds
  float gpsSamplePeriod = 1.0f;  // seconds
  double vertSpeedWindow = 600;  // seconds; ascent/descent speed while recording is over this window
  bool useBaro = true;  // fused barometric altitude (barometer not used if false)
  bool usePedometer = true;  // steps for stationary detection (step detector not used if false)
  bool filterStationary = true;  // don't record points while stationary
  bool logSensors = true;  // write raw sensor data to <track>.gpx.sensors.csv while recording (for tuning)

private:
  void loadTracks(bool archived);
  void updateTrackMarker(GpxFile* track);
  void showTrack(GpxFile* track, bool show);
  void setTrackVisible(GpxFile* track, bool visible);
  void populateArchived();
  void populateTrackList();
  void populateTrack(GpxFile* track);
  Widget* createTrackEntry(GpxFile* track);
  void viewEntireTrack(GpxFile* track);
  void updateDB(GpxFile* track);
  void removeTrackMarkers(GpxFile* track);
  void updateStats(GpxFile* track);
  void updateNotification();
  void newRoute(std::string mode);
  void createEditDialog();
  void setStatsText(const char* selector, std::string str);
  bool saveTrack(GpxFile* track);
  enum TrackView_t { TRACK_NONE=-1, TRACK_STATS=0, TRACK_PLOT, TRACK_WAYPTS };
  void setTrackWidgets(TrackView_t view);
  void startRecording();
  void closeActiveTrack();
  // UI setup
  void createStatsContent();
  void createPlotView();
  void createRouteEditor();
  void saveRoute();
  void createTrackListPanel();
  void createTrackPanel();

  Toolbar* trackToolbar = NULL;
  Widget* trackContainer = NULL;
  Menu* trackOverflow = NULL;
  std::vector<Widget*> statsWidgets;
  std::vector<Widget*> plotWidgets;
  std::vector<Widget*> wayptWidgets;

  DragDropList* tracksContent = NULL;
  Widget* archivedContent = NULL;
  Widget* trackPanel = NULL;
  Widget* archivedPanel = NULL;
  Widget* statsContent = NULL;
  TrackPlotView* plotView = NULL;
  RouteEditor* routeEditor = NULL;
  Button* pauseRecordBtn = NULL;
  Button* stopRecordBtn = NULL;
  Button* saveCurrLocBtn = NULL;
  Widget* sparkStats = NULL;
  TrackSparkline* trackSpark = NULL;
  Widget* liveStatsRow = NULL;
  Widget* nonliveStatsRow = NULL;
  Widget* wayptTabLabel = NULL;
  //Widget* editTrackContent = NULL;
  Button* tracksBtn = NULL;
  Button* recordTrackBtn = NULL;

  std::unique_ptr<FileStream> recordGPXStrm;
  double recordBaroOffset = INFINITY;  // last baro offset written to recordGPXStrm (inf: none written yet)
  BaroAltFilter baroFilter;
  MotionDetector motionDetector;
  FILE* sensorLog = NULL;
  FILE* getSensorLog();
  int serviceState() const;
  Timer* recordTimer = NULL;
  std::string trackSummary;
  TrackStats recordStats;  // incremental stats for recordedTrack while recording
  Timestamp notifyTime = 0;  // last update of recording notification
  size_t sparkRecordPts = SIZE_MAX;  // recorded track size at last sparkline update (SIZE_MAX if other track)
  Timestamp lastTrackPtTime;
  double recordLastSave = 0;
  //bool drawTrack = false;
  bool tracksDirty = true;
  bool archiveDirty = true;
  bool archiveLoaded = false;
  std::unique_ptr<SelectDialog> selectTrackDialog;
  std::unique_ptr<Dialog> newTrackDialog;
  std::unique_ptr<Dialog> editTrackDialog;

};
