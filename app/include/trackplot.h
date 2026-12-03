#pragma once

#include "gpxfile.h"
#include "ugui/widgets.h"

class TrackSliders;

class TrackPlot : public CustomWidget
{
public:
  TrackPlot();
  void draw(SvgPainter* svgp) const override;
  void setTrack(const std::vector<Waypoint>& locs, const std::vector<Waypoint>& wpts);
  real plotPosToTrackPos(real s) const;
  real trackPosToPlotPos(real s) const;
  void scrollToTrackPos(real s);

  std::function<void(real)> onHovered;
  std::function<void()> onPanZoom;

  Path2D altDistPlot, altTimePlot, spdDistPlot, spdTimePlot;
  std::vector<Waypoint> waypoints;
  double minAlt = 0, maxAlt = 0;
  double minSpd = 0, maxSpd = 0;
  double minTime = 0, maxTime = 0;
  double maxDist = 1;
  bool plotVsDist = true;
  bool plotAlt = true;
  bool plotSpd = false;
  bool vertAxis = false;
  bool darkMode = false;

  real zoomScale = 1;
  real zoomOffset = 0;
  real minOffset = 0;
  real maxZoom = 1;

  TrackSliders* sliders = NULL;
  std::string sliderAlt;
  std::string sliderSpd;

private:
  real prevCOM = 0;
  real prevPinchDist = 0;
  mutable real plotWidth = 100;

  void updateZoomOffset(real dx);
};

class TrackSparkline : public CustomWidget
{
public:
  //TrackSparkline() {}
  void draw(SvgPainter* svgp) const override;
  void setTrack(const std::vector<Waypoint>& locs);

  Path2D altDistPlot;
  double minAlt, maxAlt;
  double maxDist;
  bool darkMode = false;
};

class SliderHandle : public Button
{
public:
  enum {NO_UPDATE = 0, UPDATE = 1, FORCE_UPDATE = 2};
  SliderHandle(SvgNode* n, Widget* bg = NULL, real margin = 0);
  void setValue(real val, int update = UPDATE);
  std::function<void(real value)> onValueChanged;

  real sliderPos = 0;
  real bgMargin = 0;
  Widget* sliderBg = NULL;
};

SliderHandle* createSliderHandle(Widget* bg, real margin);

class TrackSliders : public Widget
{
public:
  using Widget::Widget;

  SliderHandle* trackSlider;
  SliderHandle* startSlider;
  SliderHandle* endSlider;
  bool editMode = false;

  void setCropHandles(real start, real end, int update);
  void setEditMode(bool editmode);
};

TrackSliders* createTrackSliders(Widget* bg, real lmargin, real bmargin);

// plot tab of track panel: altitude/speed plot w/ hover slider, and track editing (crop, excise, etc.)
class TrackPlotView : public Widget
{
public:
  TrackPlotView();
  void setTrack(GpxFile* track);  // NULL when active track is closed
  void trackMoved(GpxFile* _track) { track = _track; }  // same track at new address (e.g. route saved)
  void setDirty() { plotDirty = true; }
  void resetZoom();
  // rebuild plot if dirty and plot is shown
  void updatePlot(const std::vector<Waypoint>& locs, const std::vector<Waypoint>& wpts);
  void setHasTime(bool hastime);  // plot vs. time is only offered if track has timestamps
  void setEditMode(bool show);
  void acceptEdits() { origTrack.reset(); }  // call before setEditMode(false) to keep changes
  bool isEditing() const;
  bool selectPointNear(LngLat pos);  // show slider at track point within 10 px of pos
  MarkerID hoverMarker() const { return trackHoverMarker; }
  const Waypoint& hoverLoc() const { return trackHoverLoc; }

  std::function<void()> onTrackChanged;  // track points modified, or edit canceled
  std::function<void()> onSave;  // save button on edit toolbar
  std::function<void()> onAppend;  // "Append" track from edit overflow menu
  std::function<bool()> canEdit;  // false to prevent editing, e.g. while recording

  // call after modifying track points
  void trackChanged();

private:
  Waypoint interpTrack(const std::vector<Waypoint>& locs, double s, size_t* idxout = NULL);
  void cropSliderChanged();

  GpxFile* track = NULL;
  std::unique_ptr<GpxFile> origTrack;  // for canceling edit
  TrackPlot* trackPlot = NULL;
  TrackSliders* trackSliders = NULL;
  Toolbar* editTrackTb = NULL;
  Button* plotEditBtn = NULL;
  Button* plotVsTimeBtn = NULL;
  MarkerID trackHoverMarker = 0;
  MarkerID trackStartMarker = 0;
  MarkerID trackEndMarker = 0;
  Waypoint trackHoverLoc = LngLat{0, 0};
  double sliderPos = 0;
  double cropStart = 0;
  double cropEnd = 1;
  size_t nElevPending = 0;
  bool plotDirty = true;
};
