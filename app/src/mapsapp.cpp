#include "mapsapp.h"
#include "scene/scene.h"
#include "debug/textDisplay.h"
#include "util.h"
#include "pugixml.hpp"
#include <sys/stat.h>
#include <fstream>
#include <chrono>
#include <algorithm>
// for elevation
#include "util/elevationManager.h"
#include "data/rasterSource.h"
#include "tile/tileCache.h"
#include "debug/frameInfo.h"

#include "touchhandler.h"
#include "bookmarks.h"
#include "offlinemaps.h"
#include "tracks.h"
#include "mapsearch.h"
#include "mapsources.h"
#include "plugins.h"

#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"
#include "usvg/svgpainter.h"
#include "usvg/svgparser.h"
#include "nanovg_gl_utils.h"
#include "nanovg_sw_utils.h"
#include "mapwidgets.h"
#include "resources.h"
#if PLATFORM_IOS
#include "../ios/iosApp.h"
#elif PLATFORM_ANDROID
#include "../android/tangram/src/main/cpp/sqlite_fdvfs.h"
extern float android_getTopInset();  // in androidApp.cpp
extern std::string androidInitialQuery;
#else
#include "nfd.h"
#endif

//#define UTRACE_ENABLE
#define UTRACE_IMPLEMENTATION
#include "ulib/utrace.h"

#if !defined(DEBUG) && !defined(NDEBUG)
#error "One of DEBUG or NDEBUG must be defined!"
#endif

MapsApp* MapsApp::inst = NULL;
Platform* MapsApp::platform = NULL;
std::string MapsApp::baseDir;
YAML::Node MapsApp::config;
std::string MapsApp::configFile;
bool MapsApp::metricUnits = true;
bool MapsApp::terrain3D = true;
sqlite3* MapsApp::bkmkDB = NULL;
SQLiteDB MapsApp::placesDB;
std::vector<Color> MapsApp::markerColors;
SvgGui* MapsApp::gui = NULL;
bool MapsApp::runApplication = true;
bool (*MapsApp::startAutomationFn)(const std::string& path) = NULL;
void (*MapsApp::automationPoll)(bool frameDrawn) = NULL;
bool MapsApp::noDraw = false;
bool MapsApp::drawNextFrame = false;
bool MapsApp::simulateTouch = false;
bool MapsApp::lowPowerMode = false;
ThreadSafeQueue< std::function<void()> > MapsApp::taskQueue;
std::thread::id MapsApp::mainThreadId;
static Tooltips tooltipsInst;

std::string MapsApp::versionStr = PPVALUE_TO_STRING(MAPS_GIT_REV) + std::string("; ") + PPVALUE_TO_STRING(MAPS_GIT_DATE);
int MapsApp::versionCode = MAPS_GIT_COUNT;  // VERSION_CODE (ulib/make/version.mk): number of release tags, so tag before building a release
int MapsApp::prevVersion = 0;

struct JSCallInfo { int ncalls = 0; double secs = 0; };
static std::vector<JSCallInfo> jsCallStats;
static std::mutex jsStatsMutex;

namespace Tangram {
void reportJSTrace(uint32_t _id, double secs)
{
  std::lock_guard<std::mutex> lock(jsStatsMutex);
  if(jsCallStats.size() <= _id)
    jsCallStats.resize(_id+1);
  jsCallStats[_id].ncalls += 1;
  jsCallStats[_id].secs += secs;
}
}

static void dumpJSStats(Tangram::Scene* scene)
{
  std::lock_guard<std::mutex> lock(jsStatsMutex);
  if(scene) {
    Tangram::logMsg("*** JS stats at %s\n", ftimestr("%FT%H:%M:%S").c_str());
    auto& fns = scene->functions();
    for(size_t ii = 0; ii < fns.size() && ii < jsCallStats.size(); ++ii) {
      if(jsCallStats[ii].ncalls == 0) continue;
      std::string snip = fns[ii].substr(0, 150);
      std::replace(snip.begin(), snip.end(), '\n', ' ');
      Tangram::logMsg("JS: %10.3f us (%5d calls) for %s\n", jsCallStats[ii].secs*1E6, jsCallStats[ii].ncalls, snip.c_str());
    }
  }
  jsCallStats.clear();
}

class MapsWidget : public Widget
{
public:
  MapsWidget(MapsApp* _app);

  void draw(SvgPainter* svgp) const override;
  Rect bounds(SvgPainter* svgp) const override;
  Rect dirtyRect() const override;

  MapsApp* app;
  Rect viewport;
};

MapsWidget::MapsWidget(MapsApp* _app) : Widget(new SvgCustomNode), app(_app)
{
  onApplyLayout = [this](const Rect& src, const Rect& dest){
    if(dest != viewport) {
      Map* map = app->map.get();

      real pxscale = app->gui->paintScale;
      Rect r = window()->winBounds()*pxscale;
      int w = int(r.width() + 0.5), h = int(r.height() + 0.5);
      if(w != map->getViewportWidth() || h != map->getViewportHeight())
        map->setViewport(0, 0, w, h);

      int desth = int(dest.height()*pxscale + 0.5);
      map->setPadding(Tangram::EdgePadding(0, 0, 0, h - desth, false));

      auto margins = app->currLayout->node->hasClass("window-layout-narrow") ?
            glm::vec4(app->topInset, 0, (h - desth)/pxscale + 10, 0) :
            glm::vec4(0, 0, 0, app->getPanelWidth()+20);  // TRBL
      Tangram::TextDisplay::Instance().setMargins(margins);
      app->platform->requestRender();
    }
    if(src != dest)
      node->invalidate(true);
    viewport = dest;
    return true;
  };
}

Rect MapsWidget::bounds(SvgPainter* svgp) const
{
  return viewport;  //m_layoutTransform.mapRect(scribbleView->screenRect);
}

Rect MapsWidget::dirtyRect() const
{
  return viewport;
  //const Rect& dirty = scribbleView->dirtyRectScreen;
  //return dirty.isValid() ? m_layoutTransform.mapRect(dirty) : Rect();
}

void MapsWidget::draw(SvgPainter* svgp) const
{
  //app->map->render();
}

class ScaleBarWidget : public Widget
{
public:
  ScaleBarWidget(Map* _map) : Widget(new SvgCustomNode), map(_map) {}
  void draw(SvgPainter* svgp) const override { if(!useDirectDraw) directDraw(svgp->p); }
  Rect bounds(SvgPainter* svgp) const override;
  void directDraw(Painter* p) const;

  Map* map;
  bool useDirectDraw = false;
  bool showZoom = false;
};

Rect ScaleBarWidget::bounds(SvgPainter* svgp) const
{
  return svgp->p->getTransform().mapRect(Rect::wh(100, 24));
}

void ScaleBarWidget::directDraw(Painter* p) const
{
  //Painter* p = svgp->p;
  Rect bbox = node->bounds();
  p->save();
  if(useDirectDraw)
    p->translate(bbox.origin());
  p->translate(2, 0);

  real y = bbox.center().y * MapsApp::gui->paintScale;
  LngLat r0, r1;
  map->screenPositionToLngLat(bbox.left*MapsApp::gui->paintScale, y, &r0.longitude, &r0.latitude);
  map->screenPositionToLngLat(bbox.right*MapsApp::gui->paintScale, y, &r1.longitude, &r1.latitude);

  // steps are 1, 2, 5, 10, 20, 50, ...
  const char* format = "%.0f km";
  real dist = lngLatDist(r0, r1);
  if(!MapsApp::metricUnits) {
    dist = dist*0.621371;
    if(dist < 0.1) {
      dist = 5280*dist;
      format = "%.0f ft";
    }
    else
      format = dist < 1 ? "%.1f mi" : "%.0f mi";
  }
  else if(dist < 1) {
    dist *= 1000;
    format = "%.0f m";
  }
  real pow10 = std::pow(10, std::floor(std::log10(dist)));
  real firstdigit = dist/pow10;
  real n = firstdigit < 2 ? 1 : firstdigit < 5 ? 2 : 5;
  real scaledist = n * pow10;
  std::string str = fstring(format, scaledist);
  if(showZoom)
    str += fstring("  (z%.2f)", map->getZoom());

  real y0 = bbox.height() - 4;
  real w = bbox.width() - 4;
  p->setFillBrush(Color::NONE);
  p->setStroke(Color::WHITE, 5, Painter::RoundCap);
  p->drawLine(Point(0, y0), Point(w*scaledist/dist, y0));
  p->setStroke(Color::BLACK, 2, Painter::RoundCap);
  p->drawLine(Point(0, y0), Point(w*scaledist/dist, y0));
  // render text
  p->setFontSize(12);
  p->setStroke(Color::WHITE, 3);
  p->setStrokeAlign(Painter::StrokeOuter);
  p->setFillBrush(Color::BLACK);
  p->drawText(0, y0-6, str.c_str());
  p->restore();
}

void MapsApp::runOnMainThread(std::function<void()> fn)
{
  if(std::this_thread::get_id() == mainThreadId)
    fn();
  // platform runs task from platformProcessEvents(), so it runs even if no frame is drawn (e.g. no surface on
  //  Android while recording track)
  else
    platformRunOnAppThread(std::move(fn));
}

#define SVGGUI_UTIL_IMPLEMENTATION
#include "ugui/svggui_util.h"  // sdlEventLog for debugging

void MapsApp::sdlEvent(SDL_Event* event)
{
  //LOGW("%s", sdlEventLog(event).c_str());
  // simulate touch input w/ mouse (for testing): mouse events sent as touch events, hover events discarded
  if(simulateTouch && (event->type == SDL_FINGERDOWN || event->type == SDL_FINGERUP
      || event->type == SDL_FINGERMOTION) && event->tfinger.touchId == SDL_TOUCH_MOUSEID) {
    if(event->type == SDL_FINGERMOTION && !event->tfinger.fingerId) { return; }  // fingerId = buttons for motion
    event->tfinger.touchId = 0;
  }
  if(std::this_thread::get_id() == mainThreadId)
    gui->sdlEvent(event);
  else
    runOnMainThread([_event = *event]() mutable { gui->sdlEvent(&_event); });
}

void MapsApp::getMapBounds(LngLat& lngLatMin, LngLat& lngLatMax)
{
  Rect bounds = getMapViewport();
  int vieww = int(bounds.width() + 0.5), viewh = int(bounds.height() + 0.5);
  double lng00, lng01, lng10, lng11, lat00, lat01, lat10, lat11;
  map->screenPositionToLngLat(0, 0, &lng00, &lat00);
  map->screenPositionToLngLat(0, viewh, &lng01, &lat01);
  map->screenPositionToLngLat(vieww, 0, &lng10, &lat10);
  map->screenPositionToLngLat(vieww, viewh, &lng11, &lat11);

  lngLatMin.latitude  = std::min(std::min(lat00, lat01), std::min(lat10, lat11));
  lngLatMin.longitude = std::min(std::min(lng00, lng01), std::min(lng10, lng11));
  lngLatMax.latitude  = std::max(std::max(lat00, lat01), std::max(lat10, lat11));
  lngLatMax.longitude = std::max(std::max(lng00, lng01), std::max(lng10, lng11));
}

Rect MapsApp::getMapViewport()
{
  return mapsWidget->node->bounds().toSize()*gui->paintScale;
}

Point MapsApp::lngLatToScreenPoint(LngLat lngLat)
{
  Point p;
  map->lngLatToScreenPosition(lngLat.longitude, lngLat.latitude, &p.x, &p.y);
  return p;  //* (1/gui->paintScale);
}

LngLat MapsApp::getMapCenter()
{
  LngLat res;
  // map viewport may extend outside visible area (i.e. MapsWidget) to account for, e.g, rounded corners
  Point center = getMapViewport().center();
  map->screenPositionToLngLat(center.x, center.y, &res.longitude, &res.latitude);
  return res;
}

// this should get list of name properties from config or current scene to support other languages
std::string MapsApp::getPlaceTitle(const Properties& props) const
{
  std::string name_en, name, ref;
  props.getString("name_en", name_en);
  props.getString("name", name);
  if(!name_en.empty() && !name.empty() && name_en != name) { return name_en + " (" + name + ")"; }
  if(!name_en.empty()) { return name_en; }
  if(!name.empty()) { return name; }
  props.getString("ref", ref);
  return ref;
}

void MapsApp::setPickResult(LngLat pos, std::string namestr, const std::string& propstr, PickResultStepper stepper)
{
  static const char* placeInfoProtoSVG = R"#(
    <g layout="flex" flex-direction="column" box-anchor="hfill">
      <rect box-anchor="fill" width="48" height="48"/>
      <g class="place-info-row" layout="flex" flex-direction="row" box-anchor="hfill" margin="6 0">
        <text class="place-text" margin="0 6" font-size="14" box-anchor="hfill"></text>
        <!-- rect class="stretch" fill="none" box-anchor="fill" width="20" height="20"/ -->
        <use class="icon elevation-icon" display="none" width="18" height="18" xlink:href=":/ui-icons.svg#mountain"/>
        <text class="elevation-text" margin="0 6" font-size="14"></text>
        <use class="icon direction-icon" width="18" height="18" xlink:href=":/ui-icons.svg#arrow-narrow-up"/>
        <text class="dist-text" margin="0 6" font-size="14"></text>
      </g>
      <g class="currloc-info-row" display="none" layout="flex" flex-direction="row" box-anchor="hfill" margin="6 0">
        <text class="lnglat-text" margin="0 10" font-size="12"></text>
        <rect class="stretch" fill="none" box-anchor="fill" width="20" height="20"/>
        <use class="icon" width="18" height="18" xlink:href=":/ui-icons.svg#mountain"/>
        <text class="currloc-elevation-text" margin="0 6" font-size="14"></text>
      </g>
      <g class="action-container" layout="box" box-anchor="hfill" margin="3 0"></g>
      <g class="waypt-section" display="none" layout="flex" flex-direction="column" box-anchor="hfill">
        <rect class="separator section-hrule" margin="0 0" box-anchor="hfill" width="20" height="3.5"/>
      </g>
      <g class="bkmk-section" display="none" layout="flex" flex-direction="column" box-anchor="hfill">
        <rect class="separator section-hrule" margin="0 0" box-anchor="hfill" width="20" height="3.5"/>
      </g>
      <g class="info-section" display="none" layout="flex" flex-direction="column" box-anchor="hfill">
        <rect class="separator section-hrule" margin="0 0" box-anchor="hfill" width="20" height="3.5"/>
      </g>
    </g>
  )#";

  static std::unique_ptr<SvgNode> placeInfoProto;
  if(!placeInfoProto)
    placeInfoProto.reset(loadSVGFragment(placeInfoProtoSVG));

  const YAML::Node json = strToJson(propstr.c_str());
  Properties props = jsonToProps(json);

  std::string placetype = !propstr.empty() ? pluginManager->jsCallFn("getPlaceType", propstr) : "";
  if(namestr.empty()) namestr = getPlaceTitle(props);
  if(namestr.empty()) namestr.swap(placetype);  // we can show type instead of name if present
  if(namestr.empty()) {
    for(auto& prop : props.items()) {
      if(prop.key.find("name") != std::string::npos) {
        namestr = props.getString(prop.key);
        break;
      }
    }
  }

  std::string osmid = osmIdFromJson(json);
  pickResultCoord = pos;
  pickResultName = namestr;
  pickResultProps = propstr;
  pickResultOsmId = osmid;
  pickResultStepper = stepper;
  bool wasCurrLoc = currLocPlaceInfo;
  currLocPlaceInfo = (locMarker > 0 && pickedMarkerId == locMarker);
  flyToPickResult = true;
  if(wasCurrLoc != currLocPlaceInfo)
    updateLocMarker();
  const YAML::Node& selid = sceneConfig()["global"]["selected_osm_id"];
  if(!selid.Scalar().empty() && !selid.IsNull() && !persistBounds)
    map->updateGlobals({ SceneUpdate{"global.selected_osm_id", "~"} });  // parsing "" value fails currently

  // allow pick result to be used as waypoint
  if(mapsTracks->onPickResult())
    return;
  // leave pickResultName empty if no real name
  if(namestr.empty()) namestr = lngLatToStr(pos);

  // show marker
  if(pickResultMarker == 0)
    pickResultMarker = map->markerAdd();
  map->markerSetVisible(pickResultMarker, !currLocPlaceInfo);

  // show place info panel
  gui->deleteContents(infoContent);  //, ".listitem");
  Widget* item = new Widget(placeInfoProto->clone());
  infoContent->addWidget(item);

  showPanel(infoPanel, true);
  //Widget* minbtn = infoPanel->selectFirst(".minimize-btn");
  //if(minbtn) minbtn->setVisible(panelHistory.size() > 1);

  // actions toolbar
  Toolbar* toolbar = createToolbar();
  mapsBookmarks->addPlaceActions(toolbar);
  mapsTracks->addPlaceActions(toolbar);
  if(currLocPlaceInfo) {
    Button* followBtn = createActionbutton(MapsApp::uiIcon("nav-arrow"), "Follow");
    followBtn->onClicked = [=](){ toggleFollow(); };  //followBtn->setChecked(followState != NO_FOLLOW); };
    //followBtn->setChecked(followState != NO_FOLLOW);
    toolbar->addWidget(followBtn);
  }
  toolbar->addWidget(createStretch());

  if(json["osm_id"] && json["osm_type"].Scalar() != "node") {
    Button* showBoundsBtn = createActionbutton(MapsApp::uiIcon("border-dashed"), "Show Border");
    showBoundsBtn->onClicked = [this, id = json["osm_id"].Scalar()](){
      persistBounds = false;
      if(sceneConfig()["global"]["selected_osm_id"] != id)
        map->updateGlobals({ SceneUpdate{"global.selected_osm_id", id} });
    };
    Menu* showBoundsMenu = createMenu(Menu::VERT, false);
    showBoundsMenu->addItem("Show persistent", [=]() { showBoundsBtn->onClicked(); persistBounds = true; });
    showBoundsBtn->addWidget(showBoundsMenu);
    setupLongPressMenu(showBoundsBtn, showBoundsMenu);
    toolbar->addWidget(showBoundsBtn);
  }

  Button* shareLocBtn = createActionbutton(MapsApp::uiIcon("share"), "Share");
  std::string geoquery = Url::escapeReservedCharacters(namestr);
  shareLocBtn->onClicked = [=](){
    openURL(fstring("geo:%.7f,%.7f?q=%s", pos.latitude, pos.longitude, geoquery.c_str()).c_str());
  };
  Menu* shareLocMenu = createMenu(Menu::VERT, false);
  shareLocMenu->addItem("Copy name", [namestr]() { SDL_SetClipboardText(namestr.c_str()); });
  shareLocBtn->addWidget(shareLocMenu);
  setupLongPressMenu(shareLocBtn, shareLocMenu);
  toolbar->addWidget(shareLocBtn);
  toolbar->node->addClass("action-bar");

  item->selectFirst(".action-container")->addWidget(toolbar);

  real titlewidth = getPanelWidth() - 60;  // must be done before setText!
  TextLabel* titlelabel = static_cast<TextLabel*>(infoPanel->selectFirst(".panel-title"));
  titlelabel->setText(namestr.c_str());
  titlelabel->setText(SvgPainter::breakText(static_cast<SvgText*>(titlelabel->node), titlewidth).c_str());

  mapsBookmarks->setPlaceInfoSection(osmid, pos);

  if(currLocPlaceInfo) {
    item->selectFirst(".place-info-row")->setVisible(false);
    item->selectFirst(".currloc-info-row")->setVisible(true);
    updateLocPlaceInfo();
    return;
  }

  Widget* distwdgt = item->selectFirst(".dist-text");
  Widget* diricon = item->selectFirst(".direction-icon");
  if(distwdgt && diricon) {
    double dist = lngLatDist(currLocation.lngLat(), pos);
    double bearing = lngLatBearing(currLocation.lngLat(), pos);
    SvgUse* icon = static_cast<SvgUse*>(diricon->node);
    if(icon)
      icon->setTransform(Transform2D::rotating(bearing, icon->viewport().center()));
    diricon->setVisible(hasLocation && dist < MapProjection::EARTH_CIRCUMFERENCE_METERS/1000/4);
    distwdgt->setVisible(hasLocation);
    distwdgt->setText(distKmToStr(dist, 2, 4).c_str());
  }

  // show place type
  TextLabel* placeLabel = new TextLabel(item->containerNode()->selectFirst(".place-text"));
  if(!placetype.empty())
    placeLabel->setText(placetype.c_str());

   auto elevFn = [this](double elev){
    Widget* elevWidget = infoContent->selectFirst(".elevation-text");
    if(elevWidget) {
      elevWidget->setText(elevToStr(elev).c_str());
      infoContent->selectFirst(".elevation-icon")->setVisible(true);  //elevWidget->setVisible(true);
    }
  };

  if(const auto& ele = json["ele"])
    elevFn(ele.as<double>());
  else
    getElevation(pos, elevFn);

  Widget* infoSection = infoContent->selectFirst(".info-section");
  if(!pluginManager->placeFns.empty()) {  // !osmid.empty() &&
    std::vector<std::string> cproviders = {"None"};
    for(auto& fn : pluginManager->placeFns)
      cproviders.push_back(fn.title.c_str());

    ComboBox* providerSel = createComboBox(cproviders);
    providerSel->setIndex(placeInfoProviderIdx);
    providerSel->onChanged = [=](const char*){
      placeInfoProviderIdx = providerSel->index();
      gui->deleteContents(infoContent->selectFirst(".info-section"), ".listitem");
      if(placeInfoProviderIdx > 0)
        pluginManager->jsPlaceInfo(placeInfoProviderIdx - 1, pickResultProps, pickResultCoord);
    };
    Widget* providerRow = createRow({createTextBox("Information plugin: "), createStretch(), providerSel}, "3 6");
    infoSection->addWidget(providerRow);
    infoSection->setVisible(true);
    providerSel->onChanged("");
  }

  if(const auto& infos = json["place_info"]) {
    infoSection->setVisible(true);
    for(const auto& info : infos)
      addPlaceInfo(info["icon"].getCStr(), info["title"].getCStr(), info["value"].getCStr());
  }
  // save to history
  if(!osmid.empty() && historyMaxAge != 0) {
    static const char* addPlaceSQL = "REPLACE INTO history (type,key,title,props,lng,lat) VALUES (?,?,?,?,?,?);";
    placesDB.stmt(addPlaceSQL).bind(1, osmid, namestr, propstr, pos.longitude, pos.latitude).exec();
  }
  // must be last (or we must copy props)
  props.set("name", namestr);
  map->markerSetStylingFromPath(pickResultMarker, "layers.pick-marker.draw.marker");
  map->markerSetPoint(pickResultMarker, pos);  // geometry must be set before properties for new marker!
  map->markerSetProperties(pickResultMarker, std::move(props));  //{"priority", priority}
}

void MapsApp::placeInfoPluginError(const char* err)
{
  Button* retryBtn = createToolbutton(MapsApp::uiIcon("retry"), "Retry", true);
  retryBtn->onClicked = [=](){
    gui->deleteContents(infoContent->selectFirst(".info-section"), ".listitem");
    pluginManager->jsPlaceInfo(placeInfoProviderIdx - 1, pickResultProps, pickResultCoord);
    retryBtn->setVisible(false);
  };
  infoContent->selectFirst(".info-section")->addWidget(retryBtn);
}

void MapsApp::addPlaceInfo(const char* icon, const char* title, const char* value)
{
  static const char* rowProtoSVG = R"(
    <g class="listitem" margin="0 5" layout="box" box-anchor="hfill">
      <g class="button-wrapper" layout="box" box-anchor="fill">
        <rect box-anchor="hfill" fill="none" width="48" height="42"/>
        <rect box-anchor="fill" width="48" height="48"/>
        <g class="child-container" layout="flex" flex-direction="row" box-anchor="hfill">
          <g class="image-container" margin="2 5">
            <use class="icon weak" width="26" height="26" xlink:href=""/>
          </g>
          <g class="value-container" box-anchor="hfill" layout="box" margin="0 10"></g>
        </g>
      </g>
      <rect class="listitem-separator separator" margin="0 2 0 2" box-anchor="bottom hfill" width="20" height="1"/>
    </g>
  )";
  static std::unique_ptr<SvgNode> rowProto;
  if(!rowProto)
    rowProto.reset(loadSVGFragment(rowProtoSVG));

  Widget* row = new Widget(rowProto->clone());
  Widget* content = new Widget(row->containerNode()->selectFirst(".value-container"));
  infoContent->selectFirst(".info-section")->addWidget(row);

  auto iconUseNode = static_cast<SvgUse*>(row->containerNode()->selectFirst(".icon"));
  if(icon[0] == '<') {
    SvgDocument* svgDoc = SvgParser().parseString(icon);
    if(svgDoc)
      iconUseNode->setTarget(svgDoc, std::shared_ptr<SvgDocument>(svgDoc));
  }
  else if(icon[0])
    iconUseNode->setTarget(MapsApp::uiIcon(icon));
  else
    row->selectFirst(".image-container")->setVisible(false);  // no icon

  if(value[0] == '<') {
    SvgNode* node = loadSVGFragment(value);
    if(!node) {
      LOGE("Error parsing SVG from plugin: %s", value);
      return;
    }
    SvgContainerNode* g = node->asContainerNode();
    if(g) {
      g->setAttribute("box-anchor", "hfill");
      auto anchorNodes = g->select("a");
      for(SvgNode* a : anchorNodes) {
        // if only one link, make entire row clickable
        Button* b = new Button(anchorNodes.size() > 1 ? a : row->containerNode()->selectFirst(".button-wrapper"));
        b->onClicked = [a](){
          MapsApp::openURL(a->getStringAttr("href", a->getStringAttr("xlink:href")));
        };
      }
      auto textNodes = g->select("text");
      if(textNodes.size() == 1) {
        textNodes[0]->setAttribute("box-anchor", "left");
        SvgG* wrapper = new SvgG;
        wrapper->addChild(node);
        new TextLabel(wrapper);
        //if(!strchr(textbox->text().c_str(), '\n'))
        wrapper->setAttribute("box-anchor", "hfill");
        node = wrapper;
      }
    }
    else if(node->type() == SvgNode::IMAGE) {
      // this will be revisited when we have multiple images for display
      auto* imgnode = static_cast<SvgImage*>(node);
#if PLATFORM_IOS
      std::string imgkey = "img-" + randomStr(16);
      imgnode->setXmlId(imgkey.c_str());
      iosPlatform_getPhotoData(imgnode->m_linkStr.c_str(), [=](const void* data, size_t len, float angle){
        if(!data || !len) {
          LOGW("iOS returned no image data for %s", imgnode->m_linkStr.c_str());
          return;
        }
        Image image = Image::decodeBuffer(data, len);
        Image* pimg = new Image(std::move(image));  // std::function must be copyable
        MapsApp::runOnMainThread([=]() mutable {
          SvgNode* keynode = infoContent->containerNode()->selectFirst(("#" + imgkey).c_str());
          if(!pimg || keynode != imgnode) return;
          if(angle != 0) {
            auto tf = Transform2D::rotating(std::abs(angle)*M_PI/180.0);
            if(angle < 0) tf.scale(-1, 0);
            imgnode->setTransform(tf);
          }
          imgnode->m_image = std::move(*pimg);
          imgnode->invalidate(false);  // redraw
          delete pimg;  pimg = NULL;
        });
      });
#endif
      //Button* b = new Button(node);
      Button* b = new Button(row->containerNode()->selectFirst(".button-wrapper"));
      b->onClicked = [=](){
        // "temporary" hack to step through photo bookmarks by tapping near edge
        Rect bbox = b->node->bounds();
        if(pickResultStepper) {
          if(gui->prevFingerPos.x < bbox.left + 50) { pickResultStepper(-1); return; }
          if(gui->prevFingerPos.x > bbox.right - 50) { pickResultStepper(1); return; }
        }
        MapsApp::openURL(imgnode->m_linkStr.c_str());
      };
      imgnode->setSize(Rect::wh(getPanelWidth() - 20, 0));
    }
    else if(node->type() == SvgNode::TEXT) {
      SvgText* textnode = static_cast<SvgText*>(node);
      int textw = getPanelWidth() - (icon[0] ? 20 : 70);
      if(textnode->hasClass("wrap-text"))
        textnode->setText(SvgPainter::breakText(textnode, textw).c_str());
      else if(textnode->hasClass("elide-text"))
        SvgPainter::elideText(textnode, textw);
    }
    content->containerNode()->addChild(node);
    return;
  }

  const char* split = strchr(value, '\r');
  std::string valuestr = split ? std::string(value, split-value).c_str() : value;
  SvgText* textnode = createTextNode(valuestr.c_str());
  textnode->setAttribute("box-anchor", "left");
  //if(!strchr(valuestr.c_str(), '\n'))
  textnode->setText(SvgPainter::breakText(textnode, getPanelWidth() - 70).c_str());
  content->addWidget(new TextBox(textnode));
  if(split) {
    // collapsible section
    Widget* row2 = new Widget(rowProto->clone());
    Widget* content2 = new Widget(row2->containerNode()->selectFirst(".value-container"));
    content2->addWidget(new TextBox(createTextNode(split+1)));
    content2->node->setAttribute("font-size", "13");  // slightly smaller font

    Button* expandBtn = createToolbutton(MapsApp::uiIcon("chevron-down"), "Expand");
    expandBtn->onClicked = [=](){
      bool show = !row2->isVisible();
      expandBtn->setIcon(MapsApp::uiIcon(show ? "chevron-up" : "chevron-down"));
      row2->setVisible(show);
    };

    Widget* c = row->selectFirst(".child-container");
    //c->addWidget(createStretch());
    c->addWidget(expandBtn);

    row2->setVisible(false);
    infoContent->selectFirst(".info-section")->addWidget(row2);
  }
}

void MapsApp::longPressEvent(float x, float y)
{
  tapIsLongPress = true;
  tapEvent(x, y);

  // double lng, lat;
  // if(!map->screenPositionToLngLat(x, y, &lng, &lat))
  //   return;
  // // clear panel history unless editing track/route
  // if(!mapsTracks->activeTrack)
  //   showPanel(infoPanel);
  // setPickResult(LngLat(lng, lat), "", "");
}

void MapsApp::doubleTapEvent(float x, float y)
{
  map->handleDoubleTapGesture(x, y);
}

void MapsApp::fingerEvent(int action, float x, float y)
{
  LngLat pos;
  map->screenPositionToLngLat(x, y, &pos.longitude, &pos.latitude);

  mapsTracks->fingerEvent(action, pos);
}

void MapsApp::clearPickResult()
{
  pickResultName.clear();
  pickResultProps.clear();
  pickResultOsmId.clear();
  pickResultCoord = LngLat(NAN, NAN);
  pickResultStepper = {};
  flyToPickResult = false;
  if(pickResultMarker > 0)
    map->markerSetVisible(pickResultMarker, false);
  if(currLocPlaceInfo) {
    currLocPlaceInfo = false;
    updateLocMarker();
  }
  const YAML::Node& selid = sceneConfig()["global"]["selected_osm_id"];
  if(!selid.Scalar().empty() && !selid.IsNull() && !persistBounds)
    map->updateGlobals({ SceneUpdate{"global.selected_osm_id", "~"} });  // parsing "" value fails currently
}

void MapsApp::tapEvent(float x, float y)
{
  //LngLat location;
  map->screenPositionToLngLat(x, y, &tapLocation.longitude, &tapLocation.latitude);
#if 0  //IS_DEBUG
  double xx, yy;
  map->lngLatToScreenPosition(tapLocation.longitude, tapLocation.latitude, &xx, &yy);
  LOGD("tapEvent: %f,%f -> %f,%f (%f, %f)\n", x, y, tapLocation.longitude, tapLocation.latitude, xx, yy);
#endif

  map->pickLabelAt(x, y, [this](const Tangram::LabelPickResult* result) {
    if(!result || tapIsLongPress) { return; }
    auto& props = result->touchItem.properties;
    LOGD("Picked label: %s", result ? props->getAsString("name").c_str() : "none");
    // we'll clear history iff panel is minimized
    if(!panelContainer->isVisible())  // !mapsTracks->activeTrack)
      showPanel(infoPanel, false);
    setPickResult(result->coordinates, "", props->toJson());
    tapLocation = {NAN, NAN};
  });

  map->pickMarkerAt(x, y, [this](const Tangram::MarkerPickResult* result) {
    if(!result) return;
    LOGD("Marker %d picked", result->id);
    if(result->id == pickResultMarker) {
      if(panelContainer->isVisible())
        return;  // info panel will be closed and pick result cleared
      showPanelContainer(true);
      map->getPlatform().requestRender();  // when redisplaying panel, no map change to wake event loop, so force
    }
    else {
      //map->markerSetVisible(pickResultMarker, false);  // ???
      pickedMarkerId = result->id;
      map->screenPositionToLngLat(
          result->position[0], result->position[1], &pickResultCoord.longitude, &pickResultCoord.latitude);
      //pickResultCoord = result->coordinates;  -- just set to center of marker for polylines/polygons
    }
    tapLocation = {NAN, NAN};
  });

  map->pickFeatureAt(x, y, [this](const Tangram::FeaturePickResult* result) {
    if(!result) { return; }
    if(mapsTracks->onFeaturePicked(result)) { tapLocation = {NAN, NAN}; }
  });
}

void MapsApp::hoverEvent(float x, float y)
{
  // ???
}

void MapsApp::onMouseWheel(double x, double y, double scrollx, double scrolly, bool rotating, bool shoving)
{
  constexpr double scroll_span_multiplier = 0.05; // scaling for zoom and rotation
  constexpr double scroll_distance_multiplier = 5.0; // scaling for shove

  //x *= density;
  //y *= density;
  if (shoving) {
    map->handleShoveGesture(scroll_distance_multiplier * scrolly);
  } else if (rotating) {
    map->handleRotateGesture(x, y, scroll_span_multiplier * scrolly);
  } else {
    map->handlePinchGesture(x, y, 1.0 + scroll_span_multiplier * scrolly, 0.f);
  }
}

void MapsApp::loadSceneFile(bool async, bool setPosition)
{
  for(auto& upd : sceneUpdates) {
    if(upd.value.c_str()[0] == '#')  // handle problem w/ passing around colors
      upd.value = '"' + upd.value + '"';
  }
  // sceneFile will be used iff sceneYaml is empty
  Tangram::SceneOptions options(sceneYaml, Url(sceneFile), setPosition, sceneUpdates);  //, updates};
  options.updates.push_back(SceneUpdate{"scene.elevation_source",
      cfg()["sources"]["elevation"][0].as<std::string>("")});
  if(terrain3D) { options.updates.push_back(SceneUpdate{"scene.terrain_3d", "true"}); }
  options.updates.push_back(SceneUpdate{"global.metric_units", metricUnits ? "true" : "false"});
  options.updates.push_back(SceneUpdate{"global.shuffle_seed", std::to_string(shuffleSeed)});
  options.updates.push_back(SceneUpdate{"global.selected_osm_id", "~"});  // ensure Node exists
  options.diskTileCacheSize = 256*1024*1024;  // value for size is ignored (just >0 to enable cache)
  options.diskCacheDir = baseDir + "cache/";
  options.diskTileCacheMaxAge = cfg()["storage"]["max_age"].as<int64_t>(options.diskTileCacheMaxAge);
  // max network requests in flight, others queued newest tiles first (0: no limit)
  platform->maxUrlRequestsInFlight = cfg()["storage"]["max_requests_in_flight"].as<uint32_t>(0);
  options.preserveMarkers = true;
  options.debugStyles = Tangram::getDebugFlag(Tangram::DebugFlags::tile_bounds);
  options.metricUnits = metricUnits;
  // fallback fonts
  FSPath basePath(baseDir);
  for(const auto& font : cfg()["fallback_fonts"])
    options.fallbackFonts.push_back(Tangram::FontSourceHandle(Url(basePath.child(font.Scalar()).path)));
  // single worker much easier to debug (alternative is gdb scheduler-locking option)
#if PLATFORM_DESKTOP
  int defaultWorkers = std::min(6, std::max(2, int(std::thread::hardware_concurrency()) - 2));
#else
  int defaultWorkers = 2;
#endif
  options.numTileWorkers = cfg()["tangram"]["num_tile_workers"].as<int>(defaultWorkers);
  dumpJSStats(NULL);  // reset stats
  persistBounds = false;  // reset persistent bounds state
  map->loadScene(std::move(options), async);

  // max tile cache size
  map->getScene()->tileManager()->setCacheSize(cfg()["tile_cache_limit"].as<size_t>(512*1024*1024));
  // cover tiles: keep ancestors this many levels up of visible tiles, loaded first when tiles are missing (e.g. on
  //  fast zoom out) so view is covered quickly
  map->getScene()->tileManager()->setCoverLevels(cfg()["tile_cover_levels"].as<int>(2));
}

void MapsApp::setTerrain3D(bool enable)
{
  terrain3D = enable;
  config["terrain_3d"]["enabled"] = terrain3D;
  terrain3dCb->setChecked(terrain3D);
  mapsSources->rebuildSource(mapsSources->currSource);  //loadSceneFile();
}

void MapsApp::sendMapEvent(MapEvent_t event)
{
  mapsTracks->onMapEvent(event);
  mapsBookmarks->onMapEvent(event);
  //mapsOffline->onMapEvent(event);
  mapsSources->onMapEvent(event);
  mapsSearch->onMapEvent(event);
  pluginManager->onMapEvent(event);
}

void MapsApp::mapUpdate(double time)
{
  static double lastFrameTime = 0;

  // handle scene completion ourselves to perform necessary setup before first update
  // - this breaks syncClientTileSources() but we want to handle client sources ourselves anyway
  if(map->getScene()->isReady()) {}
  else if(map->getScene()->completeScene(map->getView())) {
    tracksDataSource->rasterSources().clear();
    if(terrain3D) {
      auto* elevMgr = map->getScene()->elevationManager();
      if(elevMgr) {
        elevMgr->m_terrainScale = sceneConfig()["global"]["terrain_3d_scale"].as<float>(1.0f);
        elevMgr->m_minElevation = sceneConfig()["global"]["terrain_3d_min_elev"].as<float>(-FLT_MAX);
      }
      auto elevsrc = getElevationSource();
      if(elevsrc)
        tracksDataSource->addRasterSource(elevsrc);
    }
    map->getScene()->tileManager()->addClientTileSource(tracksDataSource);
    //map->addTileSource(tracksDataSource);  -- Map will cache source and add to scenes automatically, which
    //  we don't want until we've added elevation source
    // show attribution ... note the hack to put OSM credits first
    std::string credits;
    for(const auto& src : sceneConfig()["sources"].pairs()) {
      std::string credit = src.second["attribution"].as<std::string>("");
      if(credit.empty()) {}
      else if(credits.empty()) { credits = credit; }
      else if(src.first == "osm") { credits = credit + " | " + credits; }
      else { credits.append(" | ").append(credit); }
    }
    std::replace(credits.begin(), credits.end(), '\n', ' ');
    attribText->setText(credits.c_str());
    attribText->setVisible(true);
    sendMapEvent(SCENE_LOADED);
  }
  else
    return;

  // hide attribution upon interaction
  if(attribText->isVisible() && !touchHandler->touchPoints.empty())
    attribText->setVisible(false);

  if(locMarkerNeedsUpdate || locMarkerAngle != orientation + map->getRotation()*180/float(M_PI)) {
    updateLocMarker();
    platform->notifyRender();  // clear requestRender() from marker update
    locMarkerNeedsUpdate = false;
  }

  // auto-pan map when dragged waypoint nears edge of map
  bool dragpan = mapsTracks->dragAutoPan(time - lastFrameTime);

  mapState = map->update(time - lastFrameTime);
  lastFrameTime = time;
  //LOG("MapState: %X", mapState.flags);
  if(dragpan || mapState.isAnimating())  // !mapState.viewComplete() - TileWorker requests rendering when new tiles ready
    platform->requestRender();
  if(!mapState.isAnimating()) {
    flyingToCurrLoc = false;
    if(followState == FOLLOW_PENDING)
      followState = FOLLOW_ORIENT;
  }

  // update map center
  auto cpos = map->getCameraPosition();
  reorientBtn->setVisible(cpos.tilt != 0 || cpos.rotation != 0);
  SvgNode* iconNode = reorientBtn->containerNode()->selectFirst(".icon");
  auto tf = Transform2D::rotating(cpos.rotation);
  if(tf != iconNode->getTransform())
    iconNode->setTransform(tf);

  // update progress indicator (shown if still loading tiles after 1 sec)
  const auto* tileMgr = map->getScene()->tileManager();
  currProgress = 1 - tileMgr->numLoadingTiles()/float(std::max(1, tileMgr->numTotalTiles()));
  if(currProgress >= 0 && currProgress < 1) {  // < 0 should not be possible ...
    if(progressWidget->isVisible())
      progressWidget->setProgress(currProgress);
    else if(!progressTimer) {
      progressTimer = gui->setTimer(1000, win.get(), progressTimer, [this](){
        progressTimer = NULL;
        progressWidget->setProgress(currProgress);
        progressWidget->setVisible(currProgress < 1);
        return 0;
      });
    }
  }
  else {
    if(progressTimer) {
      gui->removeTimer(progressTimer);
      progressTimer = NULL;
    }
    progressWidget->setVisible(false);
  }

  sendMapEvent(MAP_CHANGE);
}

// critical: release all tiles and fonts; otherwise (e.g., app hidden) just clear cache of non-visible tiles
//  (if enabled) to make us a less likely target for low memory killer
void MapsApp::onLowMemory(bool critical)
{
  // could be more aggressive if suspended, e.g., completely unload scene
  if(critical)
    map->onMemoryWarning();
  else if(cfg()["storage"]["trim_on_hidden"].as<bool>(false) && map->getScene())
    map->getScene()->tileManager()->getTileCache()->clear();
}

void MapsApp::onLowPower(int state)
{
  lowPowerMode = state && cfg()["general"]["enable_low_power"].as<bool>(true);
}

void MapsApp::onSuspend()
{
  // send events here instead of from androidApp/iosApp.cpp just to eliminate cut and paste code
  SDL_Event event = {0};
  event.type = SDL_WINDOWEVENT;  // also send SDL_APP_WILLENTERBACKGROUND? SDL_APP_DIDENTERBACKGROUND?
  event.window.event = SDL_WINDOWEVENT_FOCUS_LOST;  // closes menus, among other things
  gui->sdlEvent(&event);
  appSuspended = true;
  sendMapEvent(SUSPEND);
  saveConfig();
}

void MapsApp::onResume()
{
  SDL_Event event = {0};
  event.type = SDL_WINDOWEVENT;  // also send SDL_APP_WILLENTERFOREGROUND? SDL_APP_DIDENTERFOREGROUND?
  event.window.event = SDL_WINDOWEVENT_FOCUS_GAINED;
  gui->sdlEvent(&event);
  appSuspended = false;
  sendMapEvent(RESUME);
}

// Map::flyTo() zooms out and then back in, inappropriate for short flights
void MapsApp::gotoCameraPos(const CameraPosition& campos)
{
  if(followState >= FOLLOW_POS)
    toggleFollow();

  Point scr;
  bool vis = map->lngLatToScreenPosition(campos.longitude, campos.latitude, &scr.x, &scr.y);
  if(!vis)
    prevCamPos = map->getCameraPosition();  // save prev position unless new position already on screen
  // if point is close enough, use simple ease instead of flyTo
  Rect viewport = getMapViewport();
  Point offset = scr - viewport.center();
  if(std::abs(offset.x) < 2*viewport.width() && std::abs(offset.y) < 2*viewport.height())
    map->setCameraPositionEased(campos, std::max(0.2, std::min(offset.dist()/200, 1.0)));
  else
    map->flyTo(campos, 1.0);
}

void MapsApp::lookAt(LngLat a, LngLat b, float maxZoom, float rotation, float tilt)
{
  auto campos = map->getEnclosingCameraPosition(a, b);
  campos.zoom = std::min(maxZoom, campos.zoom - 0.25f);
  campos.rotation = rotation;
  campos.tilt = tilt;
  gotoCameraPos(campos);
}

void MapsApp::updateLocMarker()
{
  if(!locMarker) {
    if(currLocation.lngLat() == LngLat(0,0)) { return; }  // wait until we have location
    locMarker = map->markerAdd();
    map->markerSetStylingFromPath(locMarker, "layers.loc-marker.draw.marker");
    map->markerSetDrawOrder(locMarker, INT_MAX);
  }
  locMarkerAngle = orientation + map->getRotation()*180/float(M_PI);
  map->markerSetPoint(locMarker, currLocation.lngLat());
  map->markerSetProperties(locMarker, {{ {"hasfix", hasLocation ? 1 : 0}, {"selected", currLocPlaceInfo ? 1 : 0},
      {"orientation", orientation}, {"map_rotation", map->getRotation()*180/float(M_PI)}}});
}

void MapsApp::updateLocPlaceInfo()
{
  SvgText* coordnode = static_cast<SvgText*>(infoContent->containerNode()->selectFirst(".lnglat-text"));
  std::string locstr = lngLatToStr(currLocation.lngLat());
  if(currLocation.poserr > 0)
    locstr += fstring(u8" (\u00B1%.0f m)", currLocation.poserr);
  // m/s -> kph or mph
  if(!std::isnan(currLocation.spd))
    locstr += metricUnits ? fstring(" %.1f km/h", currLocation.spd*3.6)
        : fstring(" %.1f mph", currLocation.spd*2.23694);
  if(coordnode)
    coordnode->setText(locstr.c_str());

  SvgText* elevnode = static_cast<SvgText*>(infoContent->containerNode()->selectFirst(".currloc-elevation-text"));
  double elev = currLocation.alt;
  if(elevnode)
    elevnode->setText(elevToStr(elev).c_str());
}

int MapsApp::sensorFlags() const
{
  return sensorsEnabled ? SENSOR_LOCATION | (mapsTracks->useBaro ? SENSOR_BARO : 0) : 0;
}

void MapsApp::updateLocation(const Location& rawLoc)
{
  // we may get same location twice due to service for track recording (altitude not compared since
  //  currLocation.alt is barometric altitude while recording)
  double dt = rawLoc.time - currLocation.time;
  if(std::abs(dt) < 0.1 && rawLoc.lngLat() == currLocation.lngLat())
    return;
  mapsTracks->logLocation(rawLoc);

  double dr = lngLatDist(rawLoc.lngLat(), currLocation.lngLat());
  double dh = rawLoc.alt - currLocation.alt;
  float spd = currLocation.spd > 1.0f ? currLocation.spd : 1.0f;  // handle NaN
  if(rawLoc.poserr > dr && rawLoc.alterr > std::abs(dh) && rawLoc.poserr > currLocation.poserr + dt*spd) {
    LOGW("Rejecting location update: dt = %.3f s, dr = %.2f m, err = %.2f m", dt, dr, rawLoc.poserr);
    return;
  }

  if(lowPowerMode && dt < 1 && !mapsTracks->recordTrack && followState == NO_FOLLOW &&
      dh < 10 && dr < 5*MapProjection::metersPerPixelAtZoom(int(map->getZoom()))) {
    LOGD("Low Power mode - discarding location update: dt = %.3f s, dr = %.2f m, err = %.2f m", dt, dr, rawLoc.poserr);
    return;
  }
  const Location _loc = mapsTracks->fuseLocation(rawLoc);

  locMarkerNeedsUpdate = true;
  Point prevpt = lngLatToScreenPoint(currLocation.lngLat());
  Point currpt = lngLatToScreenPoint(_loc.lngLat());
  Rect viewport = getMapViewport().pad(20);
  if(viewport.contains(prevpt) || viewport.contains(currpt)) {
    platform->requestRender();
  }

  currLocation = _loc;
  if(currLocation.time <= 0)
    currLocation.time = mSecSinceEpoch()/1000.0;
  if(appSuspended) {
    mapsTracks->onMapEvent(LOC_UPDATE);
    return;
  }
#if PLATFORM_IOS
  hasLocation = _loc.poserr > 0 && _loc.poserr < 30;  // no GPS status on iOS
#endif
  //updateLocMarker();

  if(followState >= FOLLOW_POS) {
    map->setCameraPosition(map->getCameraPosition().setLngLat(_loc.lngLat()));  //, 0.1f);
  }
  if(currLocPlaceInfo) {
    updateLocPlaceInfo();
    pickResultCoord = _loc.lngLat();  // update coords for use when saving bookmark, waypoint, etc
  }
  if(initToCurrLoc) {
    recenterBtn->onClicked();
    initToCurrLoc = false;
  }

  sendMapEvent(LOC_UPDATE);
}

void MapsApp::updateGpsStatus(int satsVisible, int satsUsed)
{
  // only show if no fix yet; satsVisible < 0 if GPS disabled
  gpsStatusBtn->setVisible(satsUsed < 1 && satsVisible >= 0);
  if(satsUsed < 1 && satsVisible >= 0)
    gpsStatusBtn->setText(fstring("%d", satsVisible).c_str());  //"%d/%d", satsUsed
  bool hadloc = hasLocation;
  hasLocation = satsUsed > 0;  //|| (currLocation.poserr > 0 && currLocation.poserr < 10);  -- age of currLocation!?!
  //gpsSatsUsed = satsUsed;
  if(hasLocation != hadloc)
    updateLocMarker();
}

// values should be in degrees, not radians
void MapsApp::updateOrientation(double time, float azimuth, float pitch, float roll)
{
  float deg = azimuth - 360*std::floor(azimuth/360);
  float threshold = followState == FOLLOW_ORIENT ? 0.1f :
      (lowPowerMode && time - orientationTime < 1 ? 5.0f : 1.0f);
  if(std::abs(deg - orientation) < threshold) { return; }
  orientation = deg;
  orientationTime = time;
  // we might have to add a low-pass for this
  if(followState == FOLLOW_ORIENT) {
    auto campos = map->getCameraPosition();
    campos.rotation = -deg*float(M_PI)/180;
    map->setCameraPosition(campos); //, 0.1f);
  }
  //LOGW("orientation: %.1f deg", orientation);
  //updateLocMarker();
  locMarkerNeedsUpdate = true;
  if(getMapViewport().pad(20).contains(lngLatToScreenPoint(currLocation.lngLat()))) {
    platform->requestRender();
  }
}

void MapsApp::toggleFollow()
{
  bool follow = followState == NO_FOLLOW;
  followState = follow ? FOLLOW_PENDING : NO_FOLLOW;
  auto campos = map->getCameraPosition().setLngLat(currLocation.lngLat());
  campos.rotation = follow ? -orientation*float(M_PI)/180 : 0;
  map->setCameraPositionEased(campos, 1.0f);
  recenterBtn->setIcon(MapsApp::uiIcon(follow ? "nav-arrow" : "gps-location"));
  followGPSBtn->setChecked(follow);
}

const YAML::Node& MapsApp::sceneConfig()
{
  if(!map->getScene()->isReady() && !map->getScene()->isPendingCompletion()) {
    //assert(false);
    LOGW("MapsApp::sceneConfig(): scene still loading!");
  }
  return map->getScene()->config();
}

std::shared_ptr<TileSource> MapsApp::getElevationSource()
{
  if(map->getScene()->elevationManager())
    return map->getScene()->elevationManager()->m_elevationSource;

  auto& tileSources = map->getScene()->tileSources();
  for(const auto& srcname : cfg()["sources"]["elevation"]) {
    for(auto& src : tileSources) {
      if(src->isRaster() && src->name() == srcname.Scalar())
        return src;
    }
  }
  return nullptr;
}

static double readElevTex(const Tangram::Texture& tex, int x, int y)
{
  // see getElevation() in hillshade.yaml and https://github.com/tilezen/joerd
  if(tex.getOptions().pixelFormat == Tangram::PixelFormat::FLOAT)
    return ((float*)tex.bufferData())[y*tex.width() + x];
  GLubyte* p = tex.bufferData() + y*tex.width()*4 + x*4;
  //(red * 256 + green + blue / 256) - 32768
  return (p[0]*256 + p[1] + p[2]/256.0) - 32768;
}

static double elevationLerp(const Tangram::Raster& raster, LngLat pos)
{
  using namespace Tangram;

  TileID tileId = raster.tileID;
  const Texture& tex = *raster.texture;
  double scale = MapProjection::metersPerTileAtZoom(tileId.z);
  ProjectedMeters tileOrigin = MapProjection::tileSouthWestCorner(tileId);
  ProjectedMeters meters = MapProjection::lngLatToProjectedMeters(pos);  //glm::dvec2(tileCoord) * scale + tileOrigin;
  ProjectedMeters offset = meters - tileOrigin;
  double ox = offset.x/scale, oy = offset.y/scale;
  if(ox < 0 || ox > 1 || oy < 0 || oy > 1)
    LOGE("Elevation tile position out of range");
  // ... seems this work correctly w/o accounting for vertical flip of texture
  double x0 = ox*tex.width() - 0.5, y0 = oy*tex.height() - 0.5;  // -0.5 to adjust for pixel centers
  // we should extrapolate at edges instead of clamping - see shader in raster_contour.yaml
  int ix0 = std::max(0, int(std::floor(x0))), iy0 = std::max(0, int(std::floor(y0)));
  int ix1 = std::min(int(std::ceil(x0)), tex.width()-1), iy1 = std::min(int(std::ceil(y0)), tex.height()-1);
  double fx = x0 - ix0, fy = y0 - iy0;
  double t00 = readElevTex(tex, ix0, iy0);
  double t01 = readElevTex(tex, ix0, iy1);
  double t10 = readElevTex(tex, ix1, iy0);
  double t11 = readElevTex(tex, ix1, iy1);
  double t0 = t00 + fx*(t10 - t00);
  double t1 = t01 + fx*(t11 - t01);
  return t0 + fy*(t1 - t0);
}

double MapsApp::getElevation(LngLat pos, std::function<void(double)> callback, bool forcecall)
{
  using namespace Tangram;
  //static Raster prevTex(NOT_A_TILE, nullptr);
  if(!cachedElevTex) { cachedElevTex = std::make_unique<Raster>(NOT_A_TILE, nullptr); }

  if(cachedElevTex->texture && cachedElevTex->texture->bufferData()
      && cachedElevTex->tileID.z >= std::min(14, int(map->getZoom()))) {
    TileID tileId = lngLatTile(pos, cachedElevTex->tileID.z);
    if(tileId == cachedElevTex->tileID) {
      double elev = elevationLerp(*cachedElevTex, pos);
      if(callback) { callback(elev); }
      return elev;
    }
  }

  auto elevSrc = std::static_pointer_cast<RasterSource>(getElevationSource());
  if(!elevSrc) return 0;
  auto raster = elevSrc->getRaster(MapProjection::lngLatToProjectedMeters(pos));
  if(raster.texture && raster.texture->bufferData()) {
    cachedElevTex->texture = raster.texture;
    cachedElevTex->tileID = raster.tileID;
    double elev = elevationLerp(*cachedElevTex, pos);
    if(callback) { callback(elev); }
    return elev;
  }

  if(!callback) return 0;
  // do not use RasterSource::createTask() since we already checked RasterSource cache
  TileID tileId = lngLatTile(pos, elevSrc->maxZoom());
  auto task = std::make_shared<DataTask>(tileId, elevSrc.get());
  elevSrc->loadTileData(task, {[=](std::shared_ptr<DataTask> _task) {
    runOnMainThread([=](){
      if(_task->hasData()) {
        auto& data = *_task.get()->rawTileData;
        auto tex = std::make_unique<Texture>(TextureOptions(), false);
        if(tex->loadImageFromMemory((const uint8_t*)data.data(), data.size())) {
          cachedElevTex->texture = std::move(tex);
          cachedElevTex->tileID = tileId;
          callback(elevationLerp(*cachedElevTex, pos));
          return;
        }
      }
      if(forcecall) { callback(NAN); }
    });
  }});
  return 0;
}

std::string MapsApp::elevToStr(double meters)
{
  return fstring(metricUnits ? "%.0f m" : "%.0f ft", metricUnits ? meters : meters*3.28084);
}

// m/s -> km/h or mph
std::string MapsApp::speedToStr(double metersPerSec)
{
  double spd = metricUnits ? metersPerSec*3.6 : metersPerSec*2.23694;
  return fstring(metricUnits ? "%.*f km/h" : "%.*f mph", spd < 10 ? 2 : 1, spd);
}

std::string MapsApp::distKmToStr(double dist, int prec, int sigdig)
{
  if(!MapsApp::metricUnits) {
    double miles = dist*0.621371;
    prec = std::min(std::max(sigdig - int(std::log10(miles)) - 1, 0), prec);
    if(miles < 0.1)
      return fstring("%.0f ft", 5280*miles);
    else
      return fstring("%.*f mi", (miles < 1 && prec < 1) ? 1 : prec, miles);
  }
  prec = std::min(std::max(sigdig - int(std::log10(dist)) - 1, 0), prec);
  if(dist < 0.1 || (dist < 1 && prec > 1))
    return fstring("%.0f m", dist*1000);
  return fstring("%.*f km", prec, dist);
}

void MapsApp::dumpTileContents(float x, float y)
{
  using namespace Tangram;
  static std::mutex logMutex;
  double lng, lat;
  map->screenPositionToLngLat(x, y, &lng, &lat);

  DataTaskCb cb{[](std::shared_ptr<DataTask> task) {
    if(!task->hasData() || !task->source()) return;
    TileID id = task->tileId();
    std::string filename = baseDir + ::fstring("dump_%s_%d_%d_%d.json", task->source()->name().c_str(), id.z, id.x, id.y);
    //FileStream fout(filename.c_str(), "wb");
    std::ofstream fout(filename);
    std::lock_guard<std::mutex> lock(logMutex);
    auto tileData = task->source()->parse(*task);  //task->source() ? : Mvt::parseTile(*task, 0);
    std::vector<std::string> layerstr;
    size_t totpts = 0, totfeats = 0;
    for(const Layer& layer : tileData->layers) {
      std::vector<std::string> featstr;
      for(const Feature& feature : layer.features) {
        size_t ng = feature.polygons.size(), np = feature.points.size(), nl = feature.lines.size();
        size_t featpts = np;
        for(auto& line : feature.lines) {
          featpts += line.size();
        }
        for(auto& poly : feature.polygons) {
          for(auto& line : poly) {
            featpts += line.size();
          }
        }
        std::string geom = ng ? std::to_string(ng) + " polygons" : nl ? std::to_string(nl) + " lines" : std::to_string(np) + " points";
        geom += "; " + std::to_string(featpts) + " total points";
        featstr.push_back("{ \"properties\": " + feature.props.toJson() + ", \"geometry\": \"" + geom + "\" }");
        ++totfeats;
        totpts += featpts;
      }
      layerstr.push_back("\"" + layer.name + "\": [\n  " + joinStr(featstr, ",\n  ") + "\n]");
    }
    fout << "{" << joinStr(layerstr, ",\n\n") << "}";
    size_t nbytes = (*task).rawTileData->size();
    LOGW("Tile dumped to %s (%llu bytes unzipped, %llu features, %llu points)", filename.c_str(), nbytes, totfeats, totpts);
  }};

  auto& tileSources = map->getScene()->tileSources();
  for(auto& src : tileSources) {
    if(!src->isRaster()) {
      TileID tileId = lngLatTile(LngLat(lng, lat), int(map->getZoom()));
      while(tileId.z > src->maxZoom())
        tileId = tileId.getParent();
      auto task = std::make_shared<DataTask>(tileId, src.get());
      src->loadTileData(task, cb);
    }
  }
}

int MapsApp::getPanelWidth() const
{
  //Widget* w = panelContainer->isVisible() ? panelContainer : mainTbContainer;
  return int(mainTbContainer->node->bounds().width() + 0.5);
}

void MapsApp::populateColorPickerMenu()
{
  static const char* menuSVG = R"#(
    <g class="menu" display="none" position="absolute" box-anchor="fill" layout="box">
      <rect box-anchor="fill" width="20" height="20"/>
      <g class="child-container" box-anchor="fill"
          layout="flex" flex-direction="row" flex-wrap="wrap" justify-content="flex-start" margin="6 6">
      </g>
    </g>
  )#";

  if(!colorPickerMenu) {
    colorPickerMenu = new SharedMenu(loadSVGFragment(menuSVG), Menu::VERT_LEFT);
    win->addWidget(colorPickerMenu);
  }
  else
    gui->deleteContents(colorPickerMenu->selectFirst(".child-container"));

  for(size_t ii = 0; ii < std::min(size_t(15), markerColors.size()); ++ii) {
    Color color = markerColors[ii];
    Button* btn = new Button(widgetNode("#colorbutton"));
    btn->selectFirst(".btn-color")->node->setAttr<color_t>("fill", color.color);
    if(ii > 0 && ii % 4 == 0)
      btn->node->setAttribute("flex-break", "before");
    btn->onClicked = [=](){ static_cast<ColorPicker*>(colorPickerMenu->host)->updateColor(color.color); };
    colorPickerMenu->addItem(btn);
  }

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"));
  overflowBtn->onClicked = [this](){
    auto* colorbtn = static_cast<ColorPicker*>(colorPickerMenu->host);
    customColorDialog->setColor(colorbtn->color());
    customColorDialog->onColorAccepted =
        [=](Color c){ static_cast<ColorPicker*>(colorPickerMenu->host)->updateColor(c); };
    showModalCentered(customColorDialog.get(), gui);
  };
  colorPickerMenu->addItem(overflowBtn);
}

Button* MapsApp::addUndeleteItem(const std::string& title, const SvgNode* icon, std::function<void()> callback)
{
  auto* menuitems = undeleteMenu->selectFirst(".child-container")->containerNode();
  if(menuitems->children().size() >= 10)
    gui->deleteWidget(static_cast<Widget*>(menuitems->children().front()->ext()));
  Button* item = undeleteMenu->addItem(title.c_str(), icon, {});
  item->onClicked = [=](){
    callback();
    auto* items = menuitems;
    Widget* menuParent = undeleteMenu->parent();
    gui->deleteWidget(item);  // deletes this fn, so no captures used after this
    if(items->children().empty())
      menuParent->setVisible(false);
  };
  undeleteMenu->parent()->setVisible(true);
  return item;
}

void MapsApp::setWindowLayout(int fbWidth, int fbHeight)
{
  bool narrow = fbHeight > fbWidth && fbWidth/gui->paintScale < 700;
  if(currLayout && narrow == currLayout->node->hasClass("window-layout-narrow")) return;

  if(currLayout && !narrow && panelMaximized) {
    maximizePanel(false);  // un-maximize if going from narrow to wide
    panelMaximized = true;  // will restore when going back to narrow layout
  }
  bool wasvis = panelContainer && panelContainer->isVisible();
  if(currLayout) currLayout->setVisible(false);
  currLayout = win->selectFirst(narrow ? ".window-layout-narrow" : ".window-layout-wide");
  currLayout->setVisible(true);

  panelSplitter->setEnabled(narrow);
  panelSeparator = currLayout->selectFirst(".panel-separator");  // may be NULL
  panelContainer = currLayout->selectFirst(".panel-container");
  mainTbContainer = currLayout->selectFirst(".main-tb-container");

  mainToolbar->removeFromParent();
  mainTbContainer->addWidget(mainToolbar);

  panelContent->removeFromParent();
  panelContainer->addWidget(panelContent);

  mapsContent->removeFromParent();
  currLayout->selectFirst(".maps-container")->addWidget(mapsContent);

  // adjust scrollwidgets
  auto scrollWidgets = panelContent->select(".scrollwidget-var-height");
  for(Widget* sw : scrollWidgets)
    sw->node->setAttribute("box-anchor", narrow ? "fill" : "hfill");

  // adjust menu alignment
  auto menubtns = mainToolbar->select(".toolbutton");
  for(Widget* btn : menubtns) {
    Menu* menu = static_cast<Button*>(btn)->mMenu;
    if(menu) {
      menu->setAlign(narrow ? (menu->mAlign | Menu::ABOVE) : (menu->mAlign & ~Menu::ABOVE));
      // first menu item always closest to opening button (anchor point)
      menu->selectFirst(".child-container")->node->setAttribute("flex-direction", narrow ? "column-reverse" : "column");
    }
  }

  // let's try hiding panel title icons if we also show the main toolbar w/ the same icon
  auto panelicons = panelContent->select(".panel-icon");
  for(Widget* btn : panelicons)
    btn->setVisible(narrow);

  showPanelContainer(wasvis);
  if(narrow && panelMaximized)
    maximizePanel(true);
}

void MapsApp::createGUI(SDL_Window* sdlWin)
{
  static const char* mainWindowSVG = R"#(
    <svg class="window" layout="box">
      <g class="window-layout-narrow" display="none" box-anchor="fill" layout="flex" flex-direction="column">
        <g class="maps-container" box-anchor="fill" layout="box"></g>
        <rect class="panel-splitter background splitter" display="none" box-anchor="hfill" width="10" height="0"/>
        <g class="panel-container panel-container-narrow" display="none" box-anchor="hfill" layout="box">
          <rect class="panel-bg background" box-anchor="fill" x="0" y="0" width="20" height="20" margin="20 0 0 0" />
          <rect class="results-split-sizer" fill="none" box-anchor="hfill" width="320" height="200"/>
        </g>
        <g class="main-tb-container" box-anchor="hfill" margin="0 20 16 20" layout="box"></g>
        <rect class="bottom-inset" box-anchor="hfill" width="20" height="0"/>
      </g>

      <g class="window-layout-wide" display="none" box-anchor="fill" layout="box">
        <g class="maps-container" box-anchor="fill" layout="box"></g>
        <g class="panel-layout" box-anchor="top left" margin="20 0 0 20" layout="flex" flex-direction="column">
          <g class="main-tb-container" box-anchor="hfill" layout="box">
            <rect class="background" fill="none" x="0" y="0" width="360" height="1"/>
          </g>
          <rect class="panel-separator hrule title background" display="none" box-anchor="hfill" width="20" height="2"/>
          <g class="panel-container panel-container-wide" display="none" box-anchor="hfill" layout="box">
            <rect class="background panel-bg" box-anchor="fill" x="0" y="0" width="20" height="20"/>
          </g>
        </g>
      </g>
    </svg>
  )#";

  static const char* gpsStatusSVG = R"#(
    <g class="gps-status-button toolbutton roundbutton" layout="box" box-anchor="hfill">
      <rect class="background" box-anchor="hfill" width="36" height="22" rx="5" ry="5"/>
      <g layout="flex" flex-direction="row" box-anchor="fill">
        <g class="image-container" margin="1 2">
          <use class="icon" width="18" height="18" xlink:href=":/ui-icons.svg#satellite"/>
        </g>
        <text class="title" margin="0 4"></text>
      </g>
    </g>
  )#";

  static const char* reorientSVG = R"#(
    <g class="reorient-btn toolbutton roundbutton" layout="box">
      <circle class="background" cx="21" cy="21" r="21"/>
      <g class="toolbutton-content" margin="0 0" box-anchor="fill" layout="box">
        <use class="icon" width="28" height="28" xlink:href=":/ui-icons.svg#compass" />
      </g>
    </g>
  )#";

  Tooltips::inst = &tooltipsInst;
  TextEdit::defaultMaxLength = 65536;

  SvgDocument* winnode = createWindowNode(mainWindowSVG);
  win.reset(new Window(winnode));
  win->sdlWindow = sdlWin;
  win->isFocusable = true;  // top level window should always be focusable

#if PLATFORM_ANDROID
  Widget* mainTbContNarrow = win->selectFirst(".window-layout-narrow")->selectFirst(".main-tb-container");
#endif
#if PLATFORM_MOBILE
  Widget* panelLayoutWide = win->selectFirst(".window-layout-wide")->selectFirst(".panel-layout");
#endif
  win->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
      getSafeAreaInsets(&topInset, &bottomInset);
      if(bottomInset > 0) {
        static_cast<SvgRect*>(bottomPadding->node)->setRect(Rect::wh(20, bottomInset));
#if PLATFORM_ANDROID  // need to test on newer iPhone
        mainTbContNarrow->setMargins(0, 20, std::max(16.f, bottomInset), 20);
#endif
      }
#if PLATFORM_ANDROID
      // wide layout: keep floating toolbar clear of status bar (e.g. unfolded foldable, landscape phone)
      float statusBarH = android_getTopInset();
      panelLayoutWide->setMargins(statusBarH > 20 ? statusBarH + 4 : 20, 0, 0, 20);
#elif PLATFORM_IOS
      // wide layout: clear status bar (iPad; iPhone hides it in landscape); fixed left margin clears notch on
      //  either side (left inset isn't updated when rotating 180 deg since size doesn't change)
      panelLayoutWide->setMargins(topInset > 8 ? topInset + 4 : 12, 0, 0, 50);
#endif
      return true;
    }
    if(event->type == SDL_KEYDOWN) {
      if(event->key.keysym.sym == SDLK_ESCAPE || event->key.keysym.sym == SDLK_AC_BACK) {
        // Android won't let us disable back gesture, but we can just swallow events making it a no-op!
        if(!cfg()["ui"]["enable_back_key"].as<bool>(true)) {}
        else if(!popPanel()) {
#if PLATFORM_ANDROID
          android_sendToBack();
#elif IS_DEBUG
          MapsApp::runApplication = false;
#endif
        }
        else if(!panelContainer->isVisible()) {
          // clear all history if minimized
          while(!panelHistory.empty()) popPanel();
        }
        return true;
      }
      else if(event->key.keysym.sym == SDLK_LEFT || event->key.keysym.sym == SDLK_RIGHT) {
        if(pickResultStepper) {
          pickResultStepper(event->key.keysym.sym == SDLK_LEFT ? -1 : 1);
        }
        return true;
      }
    }
    return false;
  });

  panelContent = createBoxLayout();
  panelPager = new Pager(winnode->selectFirst(".panel-container-narrow"));
  panelPager->getNextPage = [=](bool left) {
    for(size_t ii = 0; ii < panelPages.size(); ++ii) {
      if(panelPages[ii] == panelHistory.front()) {
        if(left ? ii > 0 : ii < panelPages.size() - 1) {
          panelPager->currPage = panelHistory.back();  //panelPages[ii];
          panelPager->nextPage = panelPages[left ? (ii-1) : (ii+1)];
        }
        return;
      }
    }
  };
  panelPager->onPageChanged = [this](Widget* page){ showPanel(page); };
  // std::move() clears source fn in GCC but not clang - https://bugs.llvm.org/show_bug.cgi?id=33125
  pagerEventFilter.swap(panelPager->eventFilter);  // we set event filter on panel toolbar instead

  mapsContent = new Widget(loadSVGFragment("<g id='maps-content' box-anchor='fill' layout='box'></g>"));
  panelSplitter = new Splitter(winnode->selectFirst(".panel-splitter"),
          winnode->selectFirst(".results-split-sizer"), Splitter::BOTTOM, 200);
  panelSplitter->setSplitSize(cfg()["ui"]["split_size"].as<int>(350));
  panelSplitter->onSplitChanged = [this](real size){
    if(size == panelSplitter->minSize) {
      if(panelHistory.back()->node->hasClass("can-minimize"))
        showPanelContainer(false);  // minimize panel
      else
        while(!panelHistory.empty()) popPanel();
      panelSplitter->setSplitSize(std::max(panelSplitter->initialSize, panelSplitter->minSize + 40));
    }
  };
  // enable swipe down gesture to hide panel
  panelSplitter->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == SDL_FINGERUP || event->type == SvgGui::OUTSIDE_PRESSED) {
      if(gui->flingV.y > 1000 && std::abs(gui->flingV.x) < 500)   // flingV is in pixels/sec
        panelSplitter->onSplitChanged(panelSplitter->minSize);  // dismiss panel
      return true;
    }
    return false;
  });

  bottomPadding = new Widget(winnode->selectFirst(".bottom-inset"));

  // adjust map center to account for sidebar
  //map->setPadding({200, 0, 0, 0});

  customColorDialog.reset(new ManageColorsDialog(markerColors));
  customColorDialog->onColorListChanged = [this](){
    populateColorPickerMenu();
    auto& node = config["colors"] = YAML::Array();  //YAML::NodeType::Sequence);
    for(Color& color : markerColors)
      node.push_back( colorToStr(color) );
  };
  populateColorPickerMenu();

  infoContent = new Widget(loadSVGFragment(R"#(<g layout="box" box-anchor="hfill"></g>)#"));
  auto infoHeader = createPanelHeader(NULL, "");  //MapsApp::uiIcon("pin"), "");
  auto infoTitle = infoHeader->selectFirst(".panel-title");
  infoTitle->node->setAttribute("box-anchor", "left");  // disable elision
  infoTitle->parent()->addWidget(createStretch());
  infoPanel = createMapPanel(infoHeader, infoContent);
  infoPanel->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == MapsApp::PANEL_CLOSED)
      clearPickResult();
    return false;
  });

  // toolbar w/ buttons for search, bookmarks, tracks, sources
  mainToolbar = createMenubar();  //createToolbar();
  mainToolbar->node->addClass("main-toolbar");
  mainToolbar->selectFirst(".child-container")->node->setAttribute("justify-content", "space-between");
  mainToolbar->selectFirst(".child-container")->setMargins(0, 10);
  Button* searchBtn = mapsSearch->createPanel();
  Button* bkmkBtn = mapsBookmarks->createPanel();
  Button* tracksBtn = mapsTracks->createPanel();
  // platform starts sensors w/o barometer; enable it if configured (MapsTracks::useBaro)
  if(sensorsEnabled)
    setSensorsEnabled(sensorFlags());
  Button* sourcesBtn = mapsSources->createPanel();
  Button* pluginBtn = pluginManager->createPanel();

  //mainToolbar->autoClose = true;
  searchBtn->mMenu->autoClose = true;
  bkmkBtn->mMenu->autoClose = true;
  tracksBtn->mMenu->autoClose = true;
  sourcesBtn->mMenu->autoClose = true;

  mainToolbar->addButton(searchBtn);
  mainToolbar->addButton(bkmkBtn);
  mainToolbar->addButton(tracksBtn);
  mainToolbar->addButton(sourcesBtn);
  //mainToolbar->addButton(pluginBtn);

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More");
  Menu* overflowMenu = createMenu(Menu::VERT);
  overflowBtn->setMenu(overflowMenu);
  overflowMenu->addItem(pluginBtn);
  Button* metricCb = createCheckBoxMenuItem("Metric units");
  metricCb->onClicked = [=](){
    metricUnits = !metricUnits;
    config["metric_units"] = metricUnits;
    metricCb->setChecked(metricUnits);
    mapsSources->rebuildSource(mapsSources->currSource);  //loadSceneFile();
    while(!panelHistory.empty()) popPanel();  // to force update of panels
  };
  metricCb->setChecked(metricUnits);
  overflowMenu->addItem(metricCb);

  terrain3dCb = createCheckBoxMenuItem("3D terrain");
  terrain3dCb->onClicked = [=](){ setTerrain3D(!terrain3D); };
  terrain3dCb->setChecked(terrain3D);
  overflowMenu->addItem(terrain3dCb);

  Button* themeCb = createCheckBoxMenuItem("Light theme");
  themeCb->onClicked = [=](){
    bool light = !themeCb->checked();
    themeCb->setChecked(light);
    config["ui"]["theme"] = light ? "light" : "dark";
    SvgCssStylesheet* ss = createStylesheet(light);
    gui->setWindowStylesheet(std::unique_ptr<SvgCssStylesheet>(ss));
  };
  overflowMenu->addItem(themeCb);

  undeleteMenu = createMenu(Menu::HORZ);
  overflowMenu->addSubmenu("Undelete", undeleteMenu);
  undeleteMenu->parent()->setVisible(false);  // hidden when empty

  auto setLocFn = [this](){
    Location loc(currLocation);
    if(!std::isnan(pickResultCoord.latitude)) {
      loc.lng = pickResultCoord.longitude;
      loc.lat = pickResultCoord.latitude;
    }
    else
      map->getPosition(loc.lng, loc.lat);
    updateLocation(loc);
  };

#ifdef NDEBUG
  if(cfg()["ui"]["show_debug"].as<bool>(false))
#endif
  {
    Menu* debugMenu = createMenu(Menu::HORZ);
    const char* debugFlags[9] = {"Freeze tiles", "Proxy colors", "Tile bounds", "Label bounds",
        "Tangram info", "Draw all labels", "Tangram stats", "Selection buffer", "Depth buffer"};
    for(int ii = 0; ii < 9; ++ii) {
      Button* debugCb = createCheckBoxMenuItem(debugFlags[ii]);
      debugCb->onClicked = [=](){
        debugCb->setChecked(!debugCb->isChecked());
        setDebugFlag(Tangram::DebugFlags(ii), debugCb->isChecked());
        //loadSceneFile();  -- most debug flags shouldn't require scene reload
      };
      debugMenu->addItem(debugCb);
    }
    overflowMenu->addSubmenu("Tangram debug", debugMenu);

    // fake location updates to test track recording
    auto fakeLocFn = [this](){
      double t = mSecSinceEpoch()/1000.0;
      double lat = currLocation.lat + 0.00005*(0.5 + std::rand()/real(RAND_MAX));
      double lng = currLocation.lng + 0.00005*(0.5 + std::rand()/real(RAND_MAX));
      double alt = currLocation.alt + 0.35*(-0.5 + 2*(std::rand()/real(RAND_MAX)));
      updateLocation(Location{t, lat, lng, 10, alt, 10, NAN, 0, NAN, 0});
      updateOrientation(t, orientation + 5*std::rand()/real(RAND_MAX), 0, 0);
    };

    Menu* appDebugMenu = createMenu(Menu::HORZ);
  #if PLATFORM_DESKTOP
    Button* simTouchCb = createCheckBoxMenuItem("Simulate touch");
    simTouchCb->onClicked = [=](){
      simTouchCb->setChecked(!simTouchCb->isChecked());
      MapsApp::simulateTouch = simTouchCb->isChecked();
    };
    appDebugMenu->addItem(simTouchCb);
  #endif
    Button* offlineCb = createCheckBoxMenuItem("Offline");
    offlineCb->onClicked = [=](){
      bool offline = !offlineCb->isChecked();
      offlineCb->setChecked(offline);
      platform->isOffline = offline;
      config["force_offline"] = offline;
    };
    appDebugMenu->addItem(offlineCb);
    if(cfg()["force_offline"].as<bool>(false))
      offlineCb->onClicked();

    Timer* fakeLocTimer = NULL;
    Button* fakeLocCb = createCheckBoxMenuItem("Simulate motion");
    fakeLocCb->onClicked = [=]() mutable {
      fakeLocCb->setChecked(!fakeLocCb->isChecked());
      if(fakeLocTimer) {
        gui->removeTimer(fakeLocTimer);
        fakeLocTimer = NULL;
      }
      if(fakeLocCb->isChecked())
        fakeLocTimer = gui->setTimer(2000, win.get(), [&](){ MapsApp::runOnMainThread(fakeLocFn); return 2000; });
    };
    appDebugMenu->addItem(fakeLocCb);

    // dump contents of tile in middle of screen
    appDebugMenu->addItem("Dump tile", [this](){
      Point center = getMapViewport().center();
      dumpTileContents(center.x, center.y);
    });
    appDebugMenu->addItem("Dump YAML", [this](){
      std::string filename = baseDir + "dump_scene.yaml";
      std::ofstream fout(filename);
      fout << yamlToStr(map->getScene()->config(), 10);
      LOGW("Scene YAML dumped to %s", filename.c_str());
    });
    appDebugMenu->addItem("Print JS stats", [this](){ dumpJSStats(map->getScene()); });
    appDebugMenu->addItem("Set location", setLocFn);
    overflowMenu->addSubmenu("App debug", appDebugMenu);
  }

  mainToolbar->addButton(overflowBtn);

  // map widget and floating btns
  mapsWidget = new MapsWidget(this);
  mapsWidget->node->setAttribute("box-anchor", "fill");
  mapsWidget->isFocusable = true;
  mapsContent->addWidget(mapsWidget);

  // put handler on container so crosshair, etc. don't swallow pan
  mapsContent->addHandler([this](SvgGui* gui, SDL_Event* event){
    if(event->type == SDL_FINGERDOWN)
      gui->setPressed(mapsContent);
    return touchHandler->sdlEvent(gui, event);
  });

  // recenter, reorient btns
  // we could switch to different orientation modes (travel direction, compass direction) w/ multiple taps
  reorientBtn = new Button(loadSVGFragment(reorientSVG));  //createToolbutton(MapsApp::uiIcon("compass"), "Reorient");
  reorientBtn->setMargins(0, 0, 6, 0);
  reorientBtn->onClicked = [this](){
    if(followState == FOLLOW_ORIENT) { followState = FOLLOW_POS; }
    if(terrain3D) { setTerrain3D(false); }
    LngLat center = getMapCenter();
    CameraPosition campos = {center.longitude, center.latitude, map->getZoom(), 0, 0};
    map->setCameraPositionEased(campos, 1.0);
  };
  reorientBtn->setVisible(false);
  // prevent complete UI layout when compass icon is rotated
  reorientBtn->selectFirst(".toolbutton-content")->layoutIsolate = true;

  // Recenter (i.e. jump to GPS location) button

  Menu* recenterMenu = createMenu(Menu::VERT);
  Button* enableGPSBtn = createCheckBoxMenuItem("Enable GPS");
  enableGPSBtn->onClicked = [=](){
    sensorsEnabled = !sensorsEnabled;
    setSensorsEnabled(sensorFlags());
    enableGPSBtn->setChecked(sensorsEnabled);
    recenterBtn->setIcon(MapsApp::uiIcon(sensorsEnabled ? "gps-location" : "gps-location-off"));
    hasLocation = false;  // if enabling, still need to wait for GPS status update
    if(!sensorsEnabled) {
      gpsStatusBtn->setVisible(false);
      updateLocMarker();
    }
  };
  enableGPSBtn->setChecked(sensorsEnabled);
  recenterMenu->addItem(enableGPSBtn);

  followGPSBtn = createCheckBoxMenuItem("Follow");
  followGPSBtn->onClicked = [this](){ toggleFollow(); };
  recenterMenu->addItem(followGPSBtn);
#if PLATFORM_DESKTOP
  recenterMenu->addItem("Set Location", setLocFn);
#endif
  recenterMenu->addItem("Previous View", [this](){ gotoCameraPos(CameraPosition(prevCamPos)); });

  //recenterBtn = createToolbutton(MapsApp::uiIcon("gps-location"), "Recenter");
  recenterBtn = new Button(widgetNode("#roundbutton"));
  recenterBtn->setIcon(MapsApp::uiIcon(sensorsEnabled ? "gps-location" : "gps-location-off"));
  recenterBtn->onClicked = [=](){
    if(!sensorsEnabled) {
      sensorsEnabled = true;
      setSensorsEnabled(sensorFlags());
      enableGPSBtn->setChecked(true);
      recenterBtn->setIcon(MapsApp::uiIcon("gps-location"));
      return;
    }
    if(followState != NO_FOLLOW) { return; }
    if(currLocation.lngLat() == LngLat(0,0)) { return; }  // don't jump to Null Island

    auto campos = map->getCameraPosition().setLngLat(currLocation.lngLat());
    //campos.zoom = std::min(campos.zoom, 16.0f);
    Point loc;
    bool locvisible = map->lngLatToScreenPosition(currLocation.lng, currLocation.lat, &loc.x, &loc.y);
    if(loc.dist(getMapViewport().center())/gui->paintScale < 20) {  // && cammatch
      campos.zoom = std::min(20.0f, campos.zoom + 1);
      map->setCameraPositionEased(campos, 0.35f);
    }
    else if(!locvisible && !std::isnan(pickResultCoord.latitude) &&
        map->lngLatToScreenPosition(pickResultCoord.longitude, pickResultCoord.latitude)) {
      auto viewboth = map->getEnclosingCameraPosition(pickResultCoord, currLocation.lngLat());
      // -1 since currLocation is placed at center not edge; -0.25 or -0.5 for padding
      campos.zoom = viewboth.zoom - (terrain3D ? 1.5f : 1.25f);
      gotoCameraPos(campos);  //, 1.0);
    }
    else {
      if(campos.zoom < 12) { campos.zoom = 15; }
      if(flyingToCurrLoc)
        map->setCameraPosition(campos);  // stop animation and go to final position immediately
      else
        gotoCameraPos(campos);  //, 1.0);
      flyingToCurrLoc = !flyingToCurrLoc;
    }
  };

  recenterBtn->addWidget(recenterMenu);
  setupLongPressMenu(recenterBtn, recenterMenu);

  // GPS status button (show satellite status when searching for position)

  gpsStatusBtn = new Widget(loadSVGFragment(gpsStatusSVG));
  gpsStatusBtn->setMargins(0, 0, 6, 0);
  gpsStatusBtn->setVisible(false);

  progressWidget = new ProgressCircleWidget;
  progressWidget->setMargins(0, 0, 6, 0);
  progressWidget->setVisible(false);

  bool revbtns = cfg()["ui"]["reverse_map_btns"].as<bool>(false);
  Widget* floatToolbar = createColumn({progressWidget, gpsStatusBtn, reorientBtn, recenterBtn});
  floatToolbar->node->setAttribute("box-anchor", revbtns ? "bottom left" : "bottom right");
  floatToolbar->setMargins(10, 10);
  floatToolbar->layoutIsolate = true;
  mapsContent->addWidget(floatToolbar);

  scaleBar = new ScaleBarWidget(map.get());
  scaleBar->node->setAttribute("box-anchor", revbtns ? "bottom right" : "bottom left");
  scaleBar->setMargins(6, 10);
  scaleBar->showZoom = IS_DEBUG || cfg()["ui"]["show_debug"].as<bool>(false);
  mapsContent->addWidget(scaleBar);

  crossHair = new CrosshairWidget();
  crossHair->setVisible(false);
  crossHair->layoutIsolate = true;  // this doesn't really help since distance text also changes
  mapsContent->addWidget(crossHair);

  legendContainer = createColumn();
  legendContainer->node->setAttribute("box-anchor", "hfill bottom");
  legendContainer->node->addClass("legend");
  legendContainer->setMargins(0, 0, 14, 0);  // shift above scale bar
  mapsContent->addWidget(legendContainer);

  // attribution text
  static const char* attribSVG = R"#(
    <g class="attrib-container" box-anchor="hfill bottom" margin="6 100" layout="box">
      <text class="attrib-text" font-size="12" stroke="white" stroke-width="3" stroke-alignment="outer" box-anchor="hfill"></text>
    </g>
  )#";
  Button* attribBtn = new Button(loadSVGFragment(attribSVG));
  attribText = new TextLabel(attribBtn->containerNode()->firstChild());
  attribBtn->onClicked = [this](){ mapsSources->populateSourceEdit(mapsSources->currSource); };
  mapsContent->addWidget(attribBtn);

  // misc setup
  placeInfoProviderIdx = 1;  //pluginManager->placeFns.size();
  // set window stylesheet
  themeCb->setChecked(cfg()["ui"]["theme"].as<std::string>("") != "light");
  themeCb->onClicked();

  // need to update map sources from old version ... there will probably be changes to default sources
  //  in every release for the forseeable future
  if(prevVersion < versionCode) {  //if(prevVersion == 1) {
    FSPath path = FSPath(configFile).parent().child("mapsources.default.yaml");
    mapsSources->syncImportFile(path.path);
  }

  gui->showWindow(win.get(), NULL);

#if PLATFORM_ANDROID
  if(prevVersion == 0) {
    MapsApp::messageBox("Choose folder", "To use an external data folder, enable All Files Access for Ascend"
        " in Android settings, then choose OK to select a folder.", {"OK", "Cancel"},
        [=](std::string res){
          if(res != "OK") { return; }
          MapsApp::pickFolderDialog([this](const char* path){
            PLATFORM_LOG("Selected data folder: %s\n", path);
            if(!FSPath(path, ".nomedia").exists("wb")) {
              messageBox("Error", "Unable to write to selected folder - All Files Access not enabled?", {"OK"});
              config["prev_version"] = 0;  // try again when reopened
              return;
            }
            config["base_directory"] = path;
            saveConfig();
            messageBox("Reopen", "Please reopen the application to use new data folder.", {"OK"});
                //[](std::string){ runApplication = false; });  -- just freezes app w/o exiting
          });
        });
  }
#endif

  // on desktop, command line options could override startup behavior
#if PLATFORM_MOBILE
  mapsOffline->resumeDownloads();
  mapsSources->rebuildSource(cfg()["sources"]["last_source"].Scalar());
#endif
}

void MapsApp::showPanelContainer(bool show)
{
  if(!panelHistory.empty() && !show)
    panelHistory.back()->setVisible(false);  // to send INVISIBLE event to panel
  panelContainer->setVisible(show);
  if(panelSeparator)
    panelSeparator->setVisible(show);
  if(panelSplitter->isEnabled()) {
    panelSplitter->setVisible(show);
    mainTbContainer->setVisible(!show);
    bottomPadding->setVisible(show);
  }
  if(!panelHistory.empty() && show)
    panelHistory.back()->setVisible(true);  // to send VISIBLE event to panel
  panelMinimized = !panelHistory.empty() && !show;
}

void MapsApp::showPanel(Widget* panel, bool isSubPanel)
{
  if(!panelHistory.empty()) {
    if(panelHistory.back() == panel) {
      panel->setVisible(true);
      showPanelContainer(true);
      return;
    }
    if(panelHistory.size() > 1 && panelHistory[panelHistory.size() - 2] == panel) {
      popPanel();
      return;
    }
    panelHistory.back()->setVisible(false);
    if(!isSubPanel) {
      for(Widget* w : panelHistory)
        w->sdlUserEvent(gui, PANEL_CLOSED);
      panelHistory.clear();
      panelToSkip = NULL;
    }
    else  // remove previous instance from history (should only apply to place info panel)
      panelHistory.erase(std::remove(panelHistory.begin(), panelHistory.end(), panel), panelHistory.end());
  }
  bool wasminimized = panelMinimized && !panelHistory.empty();  // preserve minimized state
  panelHistory.push_back(panel);
  panel->setVisible(true);
  showPanelContainer(true);
  panelMinimized = wasminimized;
  panel->sdlUserEvent(gui, PANEL_OPENED);
}

bool MapsApp::popPanel()
{
  if(panelHistory.empty())
    return false;
  Widget* popped = panelHistory.back();
  popped->setVisible(false);
  panelHistory.pop_back();
  popped->sdlUserEvent(gui, PANEL_CLOSED);

  if(!panelHistory.empty() && panelHistory.back() == panelToSkip) {
    // hack to handle the few cases where we want to go directly to a subpanel (e.g. directions)
    panelToSkip = NULL;
    return popPanel();
  }
  if(panelHistory.empty() || panelMinimized)
    showPanelContainer(false);
  else
    panelHistory.back()->setVisible(true);

  return true;
}

void MapsApp::maximizePanel(bool maximize)
{
  panelMaximized = maximize;
  if(!currLayout->node->hasClass("window-layout-narrow") || panelHistory.empty()) return;
#if PLATFORM_MOBILE
  Widget* panelhdr = panelHistory.back()->selectFirst(".panel-header");
  if(panelhdr)
    panelhdr->selectFirst(".child-container")->setMargins(maximize ? topInset : 0, 0, 0, 0);
#endif
  currLayout->selectFirst(".maps-container")->setVisible(!maximize);
  //currLayout->selectFirst(".top-inset")->setVisible(PLATFORM_MOBILE && maximize);
  panelContainer->node->setAttribute("box-anchor", maximize ? "fill" : "hfill");
  panelSplitter->setEnabled(!maximize);
  bool isLight = cfg()["ui"]["theme"].as<std::string>("") == "light";
  // top-inset uses panel header color, which is inverted from theme
  notifyStatusBarBG(maximize ? !isLight : !sceneConfig()["application"]["dark_base_map"].as<bool>(false));

  //Widget* minbtn = panelHistory.back()->selectFirst(".minimize-btn");
  //if(minbtn)
  //  minbtn->setVisible(!maximize);
}

// make this a static method or standalone fn?
Toolbar* MapsApp::createPanelHeader(const SvgNode* icon, const char* title)
{
  Toolbar* toolbar = new Toolbar(widgetNode("#panel-header"));
  auto backBtn = createToolbutton(MapsApp::uiIcon("back"));
  backBtn->onClicked = [this](){ popPanel(); };
  toolbar->addWidget(backBtn);
  Widget* titleWidget = new Widget(widgetNode("#panel-header-title"));
  // need widget to show/hide icon in setWindowLayout()
  Widget* iconWidget = new Widget(titleWidget->node->selectFirst(".panel-icon"));
  if(icon)
    static_cast<SvgUse*>(iconWidget->node)->setTarget(icon);
  TextLabel* titleLabel = new TextLabel(titleWidget->node->selectFirst(".panel-title"));
  titleLabel->setText(title);
  //static_cast<SvgText*>(titleWidget->containerNode()->selectFirst("text"))->setText(title);
  toolbar->addWidget(titleWidget);

  toolbar->addHandler([=](SvgGui* gui, SDL_Event* event){
    if(event->type == SDL_FINGERDOWN && event->tfinger.fingerId == SDL_BUTTON_LMASK) {
      gui->setPressed(toolbar);  // accept press event if a child hasn't
    }
    else if(event->type == SDL_FINGERMOTION && event->tfinger.fingerId == SDL_BUTTON_LMASK
        //&& event->tfinger.touchId != SDL_TOUCH_MOUSEID  -- at least need to allow splitter!!!
        && gui->menuStack.empty()  // don't interfere with menu
        && gui->fingerClicks == 0  // require sufficient motion before activation
        && (!gui->pressedWidget || gui->pressedWidget->isDescendantOf(toolbar))) {
      if(gui->pressedWidget)
        gui->pressedWidget->sdlUserEvent(gui, SvgGui::OUTSIDE_PRESSED, 0, event, NULL);  //this);
      auto& p0 = gui->pressEvent.tfinger;
      auto& p1 = event->tfinger;
      if(std::abs(p1.x-p0.x) > std::abs(p1.y-p0.y)) {
        pagerEventFilter(gui, toolbar, &gui->pressEvent);  // send to Pager
        gui->setPressed(panelPager);
        return pagerEventFilter(gui, toolbar, event);
      }
      else {
        panelSplitter->sdlEvent(gui, &gui->pressEvent);  // send to splitter
      }
    }
    else
      return false;
    return true;
  });

  toolbar->eventFilter = [=](SvgGui* gui, Widget* widget, SDL_Event* event){
    if(gui->pressedWidget == panelPager)
      return pagerEventFilter(gui, widget, event);
    if(gui->pressedWidget == panelSplitter || gui->pressedWidget == toolbar)
      return false;
    if(event->type == SDL_FINGERMOTION && event->tfinger.fingerId == SDL_BUTTON_LMASK)
      return toolbar->sdlEvent(gui, event);  // send to splitter
    return false;
  };

  return toolbar;
}

Button* MapsApp::createPanelButton(const SvgNode* icon, const char* title, Widget* panel, bool menuitem)
{
  static const char* protoSVG = R"#(
    <g id="toolbutton" class="toolbutton" layout="box">
      <rect class="background" box-anchor="hfill" width="36" height="42"/>
      <rect class="checkmark" box-anchor="bottom hfill" margin="0 2" fill="none" width="36" height="3"/>
      <g margin="0 3" box-anchor="fill" layout="flex" flex-direction="column">
        <use class="icon" width="36" height="36" xlink:href="" />
        <text class="title" display="none" margin="0 9"></text>
      </g>
    </g>
  )#";
  static std::unique_ptr<SvgNode> proto;
  if(!proto)
    proto.reset(loadSVGFragment(protoSVG));

  Button* btn = NULL;
  if(menuitem)
    btn = createMenuItem(title, icon);
  else {
    btn = new Button(proto->clone());
    btn->setIcon(icon);
    btn->setTitle(title);
    setupTooltip(btn, title);
    panelPages.push_back(panel);
  }

  panel->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == MapsApp::PANEL_OPENED)
      btn->setChecked(true);
    else if(event->type == MapsApp::PANEL_CLOSED)
      btn->setChecked(false);
    return false;  // continue to next handler
  });

  btn->onClicked = [=](){
    if(btn->isChecked()) {
      if(panelHistory.back()->node->hasClass("can-minimize"))
        showPanelContainer(!panelContainer->isVisible());
      else
        while(!panelHistory.empty()) popPanel();
    }
    else
      showPanel(panel);
  };

  return btn;
}

Widget* MapsApp::createMapPanel(Toolbar* header, Widget* content, Widget* fixedContent, bool canMinimize)
{
  // on mobile, easier to just swipe down to minimize instead of tapping button
  //if(PLATFORM_DESKTOP && canMinimize) {
  //  auto minimizeBtn = createToolbutton(MapsApp::uiIcon("chevron-down"));
  //  minimizeBtn->node->addClass("minimize-btn");
  //  minimizeBtn->onClicked = [this](){ showPanelContainer(false); };
  //  header->addWidget(minimizeBtn);
  //}

  Widget* panel = createColumn();
  if(canMinimize) panel->node->addClass("can-minimize");
  panel->node->setAttribute("box-anchor", "fill");
  panel->addWidget(header);
  panel->addWidget(createHRule(2, "", "panel-hrule"));
  if(fixedContent)
    panel->addWidget(fixedContent);
  if(content) {
    real fixedh = fixedContent ? fixedContent->node->bounds().height() : 0;
    content->node->setAttribute("box-anchor", "hfill");  // vertical scrolling only
    auto* scrollWidget = createScrollWidget(content, 120, -160 - fixedh);
    panel->addWidget(scrollWidget);
  }

  panel->setVisible(false);
  panelContent->addWidget(panel);
  return panel;
}

//enum MessageType {Info, Question, Warning, Error};
void MapsApp::messageBox(std::string title, std::string message,
    std::vector<std::string> buttons, std::function<void(std::string)> callback)
{
  if(!gui || gui->windows.empty()) {
    taskQueue.push_back([=](){ messageBox(title, message, buttons, callback); });
    return;
  }
  // copied from syncscribble
  Dialog* dialog = createDialog(title.c_str());
  Widget* dialogBody = dialog->selectFirst(".body-container");

  for(size_t ii = 0; ii < buttons.size(); ++ii) {
    Button* btn = dialog->addButton(buttons[ii].c_str(), [=](){ dialog->finish(int(ii)); });
    if(ii == 0)
      dialog->acceptBtn = btn;
    if(ii + 1 == buttons.size())
      dialog->cancelBtn = btn;
  }

  dialogBody->setMargins(10);
  SvgText* msgNode = createTextNode(message.c_str());
  dialogBody->addWidget(new Widget(msgNode));
  // stylesheet must be set to measure text
  dialog->documentNode()->setStylesheet(gui->windowStylesheet);
  dialog->documentNode()->restyle();
  // wrap message text as needed
  std::string bmsg = SvgPainter::breakText(msgNode, std::min(800.0, 0.8*gui->windows.front()->winBounds().width()));
  if(bmsg != message) {
    msgNode->clearText();
    msgNode->addText(bmsg.c_str());
  }

  dialog->onFinished = [=](int res){
    if(callback)
      callback(buttons[res]);
    //delete dialog;  //gui->deleteWidget(dialog);  -- Window deletes node
    SvgGui::delayDeleteWin(dialog);  // immediate deletion causes crash when closing link dialog by dbl click
  };
  gui->showModal(dialog, gui->windows.front()->modalOrSelf());
}

SvgNode* MapsApp::uiIcon(const char* id)
{
  return ::uiIcon(id);
}

std::string PlatformFile::sqliteFileURI(std::string path, const char* params)
{
  std::string uri = "file://";
#ifdef _WIN32
  std::replace(path.begin(), path.end(), '\\', '/');
  // drive letter path (C:/...) needs leading '/' so it isn't parsed as URI authority
  if(path.size() >= 2 && path[1] == ':') uri.push_back('/');
#endif
  for(char c : path) {
    // '?' and '#' would end path; '%' would be decoded; quote would end SQL string literal
    if(c == '%' || c == '?' || c == '#' || c == '\'') { uri += fstring("%%%02X", (unsigned char)c); }
    else uri.push_back(c);
  }
  if(params && params[0]) { uri.push_back('?'); uri += params; }
  return uri;
}

#if PLATFORM_DESKTOP
class DesktopFile : public PlatformFile
{
public:
  std::string mPath;
  DesktopFile(std::string _path) : mPath(_path) {}
  std::string fsPath() const override { return mPath; }
  std::string sqliteURI() const override { return sqliteFileURI(mPath); }
  std::vector<char> readAll() const override {
    std::vector<char> buff;
    readFile(&buff, mPath.c_str());
    return buff;
  }
};

void MapsApp::openFileDialog(std::vector<FileDialogFilter_t> filters, PlatformFileFn_t callback)
{
  nfdchar_t* outPath;
  nfdresult_t result = NFD_OpenDialog(&outPath, (nfdfilteritem_t*)filters.data(), filters.size(), NULL);
  if(result == NFD_OKAY) {
    callback(std::make_unique<DesktopFile>(outPath));
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_OpenDialog error: %s", NFD_GetError());
}

void MapsApp::pickFolderDialog(FilePathFn_t callback, bool readonly)
{
  nfdchar_t* outPath;
  nfdresult_t result = NFD_PickFolder(&outPath, NULL);
  if(result == NFD_OKAY) {
    callback(outPath);
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_PickFolder error: %s", NFD_GetError());
}

void MapsApp::saveFileDialog(std::vector<FileDialogFilter_t> filters, std::string name, FilePathFn_t callback)
{
  ASSERT(!filters.empty() && "saveFileDialog requires filters!");  // filters required for Android, so test here
  nfdchar_t* outPath;
  if(!filters.empty())
    name.append(".").append(filters.back().spec);
  nfdresult_t result = NFD_SaveDialog(&outPath, (nfdfilteritem_t*)filters.data(), filters.size(), NULL, name.c_str());
  if(result == NFD_OKAY) {
    callback(outPath);
    NFD_FreePath(outPath);
  }
  else
    LOGE("NFD_SaveDialog error: %s", NFD_GetError());
}
#endif

void MapsApp::onFileDropped(std::unique_ptr<PlatformFile> file)
{
  FSPath path(file->fsPath());
  if(path.extension() == "gpx" || path.extension() == "GPX") {
    showPanel(mapsTracks->tracksPanel);
    mapsTracks->loadTrackGPX(std::move(file));
  }
  else
    LOGW("Unknown file received: %s", file->fsPath().c_str());
}

#include "util/yamlUtil.h"

bool MapsApp::loadConfig(const char* assetPath)
{
  FSPath configPath(baseDir, "config.yaml");
  FSPath configDfltPath(baseDir, "config.default.yaml");
  bool firstrun = !configDfltPath.exists();
  if(firstrun)
    extractAssets(assetPath);

  config = YAML::LoadFile(configPath.exists() ? configPath.path : configDfltPath.path);
  if(!config) {
    LOGE("Unable to load config file %s", configPath.c_str());
    messageBox("Error", "Error loading config!  Restore config.yaml or reinstall the application.", {"OK"});
    //*(volatile int*)0 = 0;  //exit(1) -- Android repeatedly restarts app
    return false;  // do not set configFile so we don't write to it!
  }

  std::string newdir = cfg()["base_directory"].as<std::string>("");
  // make sure we can still write the external directory
  if(!newdir.empty() && FSPath(newdir, ".nomedia").exists("wb")) {
    baseDir = FSPath(newdir, "").path;
    return loadConfig(baseDir.c_str());
  }

  configFile = configPath.c_str();
  prevVersion = cfg()["prev_version"].as<int>(0);
  // set prev_version < 0 to update assets every run
  if(prevVersion < versionCode && prevVersion >= 0)
    config["prev_version"] = versionCode;

  // merge in new config.default.yaml
  if(prevVersion < versionCode && !firstrun) {
    extractAssets(assetPath);
    auto newconfig = YAML::LoadFile(configDfltPath.path);
    if(newconfig) {
      Tangram::YamlUtil::mergeMapFields(newconfig, std::move(config));
      config = std::move(newconfig);
    }
    // migrations; unfortunately array values in config are a mess
    if(prevVersion < 13 && cfg()["sources"]["common_imports"][0] != "scenes/common.yaml") {
      config["sources"]["common_imports"].insert(0, "scenes/common.yaml");
    }
  }

  return prevVersion < versionCode;
}

// note that we need to saveConfig whenever app is paused on mobile, so easiest for MapsComponents to just
//  update config as soon as change is made (vs. us having to broadcast a signal on pause)
void MapsApp::saveConfig()
{
  CameraPosition pos = map->getCameraPosition(true);  // get 2D pos since pos restored before scene loaded
  // should never happen, but if camera position is corrupted, don't persist it!
  if(!std::isnan(pos.longitude) && !std::isnan(pos.latitude)
       && pos.zoom > 0 && !std::isnan(pos.rotation) && !std::isnan(pos.tilt)) {
    auto& view = config["view"];
    view["lng"] = pos.longitude;
    view["lat"] = pos.latitude;
    view["zoom"] = pos.zoom;
    view["rotation"] = pos.rotation;
    view["tilt"] = pos.tilt;
  }

  config["ui"]["split_size"] = int(panelSplitter->currSize);

  std::string s = yamlToStr(config, 10);
  FileStream fs(configFile.c_str(), "wb");
  fs.write(s.c_str(), s.size());
}

void MapsApp::setDpi(float dpi)
{
  dpi = std::max(150.0f, std::min(dpi, 600.0f));  // scaling < 1 gives poor quality
  float ui_scale = cfg()["ui"]["ui_scale"].as<float>(1.0f);
  gui->paintScale = ui_scale*dpi/150.0;
  gui->inputScale = 1/gui->paintScale;
  SvgLength::defaultDpi = ui_scale*dpi;
  // Map takes coords in raw pixels (i.e. pixelScale doesn't apply to input coords)
  touchHandler->xyScale = float(gui->paintScale);
  map->setPixelScale(cfg()["ui"]["map_scale"].as<float>(1.0f) * dpi/150.0f);
}

MapsApp::MapsApp(Platform* _platform) : touchHandler(new TouchHandler(this))
{
  TRACE_INIT();
  inst = this;
  platform = _platform;
  mainThreadId = std::this_thread::get_id();
  metricUnits = cfg()["metric_units"].as<bool>(true);
  terrain3D = cfg()["terrain_3d"]["enabled"].as<bool>(false);
  // Google Maps and Apple Maps use opposite scaling for this gesture, so definitely needs to be configurable
  touchHandler->dblTapDragScale = cfg()["gestures"]["dbl_tap_drag_scale"].as<float>(1.0f);
  shuffleSeed = cfg()["random_shuffle_seed"].as<bool>(true) ? std::rand() : 0;
  platform->defaultUserAgent = ("Tangram/1.0 (" PLATFORM_NAME "; v") + std::to_string(versionCode) + ")";

  initResources(baseDir.c_str());

  gui = new SvgGui();
  // preset colors for tracks and bookmarks
  for(const auto& colorstr : cfg()["colors"])
    markerColors.push_back(parseColor(colorstr.Scalar()));

  // DB setup
#if PLATFORM_ANDROID
  sqlite3_fdvfs_init("fdvfs", 0, NULL);
#endif
  //sqlite3_config(SQLITE_CONFIG_URI, 1);  -- enable at compile time instead (here is too late on Android)
  FSPath dbPath(baseDir, "places.sqlite");
  if(sqlite3_open_v2(dbPath.c_str(), &bkmkDB, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
    LOGE("Error creating %s", dbPath.c_str());
    sqlite3_close(bkmkDB);
    bkmkDB = NULL;
  }
  else {
    placesDB.db = bkmkDB;
    if(sqlite3_create_function(bkmkDB, "osmSearchRank", 3, SQLITE_UTF8, 0, udf_osmSearchRank, 0, 0) != SQLITE_OK)
      LOGE("sqlite3_create_function: error creating osmSearchRank for places DB");

    static const char* historySchema = R"SQL(BEGIN;
      CREATE TABLE IF NOT EXISTS history(
        type INTEGER,
        key TEXT COLLATE NOCASE,
        title TEXT,
        props TEXT,
        lng REAL,
        lat REAL,
        timestamp INTEGER DEFAULT (CAST(strftime('%s') AS INTEGER))
      );
      CREATE UNIQUE INDEX IF NOT EXISTS idx_history_type_key ON history(type, key);
      CREATE INDEX IF NOT EXISTS idx_history_timestamp ON history(timestamp);
      COMMIT;)SQL";
    placesDB.exec(historySchema);
    // remove old history
    historyMaxAge = cfg()["search"]["history_max_age"].as<int64_t>(15552000);  // 6 months
    placesDB.stmt("DELETE FROM history WHERE timestamp < CAST(strftime('%s') AS INTEGER) - ?;").bind(historyMaxAge).exec();
  }

  // create required folders
  createPath(FSPath(baseDir, "cache")); //, 0777);
  createPath(FSPath(baseDir, "tracks")); //, 0777);
  createPath(FSPath(baseDir, ".trash"));  //, 0777);
  removeDir(FSPath(baseDir, ".trash"), false);  // empty trash

  // cache management - notifyStorage() is called by MBTilesDataSource when tiles are stored
  platform->onNotifyStorage = MapsOffline::onCacheGrowth;

  // GLES 3 needed on iOS for highp float textures
  //Tangram::ShaderSource::glesVersion = 300;  ... now detected in gl/hardware.cpp
  map = std::make_unique<Tangram::Map>(std::unique_ptr<Platform>(_platform));
  // Scene::onReady() remains false until after first call to Map::update()!
  //map->setSceneReadyListener([this](Tangram::SceneID id, const Tangram::SceneError*) {});
  //map->setCameraAnimationListener([this](bool finished){ sendMapEvent(CAMERA_EASE_DONE); });
  map->setPickRadius(cfg()["ui"]["pick_radius"].as<float>(3.0f));

  tracksDataSource = std::make_shared<ClientDataSource>(
      *platform, "tracks", "", false, TileSource::ZoomOptions(-1, -1, 14, 0));

  // Setup UI panels
  mapsSources = std::make_unique<MapsSources>(this);
  mapsOffline = std::make_unique<MapsOffline>(this);
  MapsOffline::onCacheGrowth(0);  // initial cache size check
  pluginManager = std::make_unique<PluginManager>(this);
  // no longer recreated when scene loaded
  mapsTracks = std::make_unique<MapsTracks>(this);
  mapsSearch = std::make_unique<MapsSearch>(this);
  mapsBookmarks = std::make_unique<MapsBookmarks>(this);

  // default position: Alamo Square, SF - overridden by scene camera position if async load
  CameraPosition pos;
  const auto& view = cfg()["view"];
  pos.longitude = view["lng"].as<double>(-122.434668);
  pos.latitude = view["lat"].as<double>(37.776444);
  pos.zoom = view["zoom"].as<float>(15);
  pos.rotation = view["rotation"].as<float>(0);
  pos.tilt = view["tilt"].as<float>(0);
  if(!view["lng"]) initToCurrLoc = true;
  map->setCameraPosition(pos);
  prevCamPos = pos;  // avoid 0,0
}

MapsApp::~MapsApp()
{
  // while(sqlite3_stmt* stmt = sqlite3_next_stmt(bkmkDB, NULL))
  //   LOGW("SQLite statement was not finalized: %s", sqlite3_sql(stmt));  //sqlite3_finalize(stmt);
  // sqlite3_close(bkmkDB);
  bkmkDB = NULL;  // now managed by placesDB object

  gui->closeWindow(win.get());
  delete gui;  gui = NULL;

  if(nvglFB)
    nvgluDeleteFramebuffer(nvglFB);
  if(nvglBlit)
    nvgswuDeleteBlitter(nvglBlit);
}

bool MapsApp::drawFrame(int fbWidth, int fbHeight)
{
  using Tangram::FrameInfo;

  std::function<void()> queuedFn;
  while(taskQueue.pop_front(queuedFn))
    queuedFn();

  if(!runApplication || appSuspended) return false;

  if(glNeedsInit) {
    glNeedsInit = false;
    map->setupGL();
#ifdef MAPS_TANGRAM_FBO
    int samples = cfg()["tangram"]["msaa_samples"].as<int>(4);
    mapsFBFlags = NVGLU_FB_DEPTH | (samples << NVGLU_SAMPLES_SHIFT);
    mapsFB = nvgluCreateFramebuffer(NULL, 0, 0, NVGLU_NO_NVG_IMAGE | mapsFBFlags);
#endif
    // Painter created here since GL context required to build shaders
    // ALIGN_SCISSOR needed only due to rotated direction-icon inside scroll area
    if(cfg()["ui"]["gpu_render"].as<bool>(true)) {
      nvglFB = nvgluCreateFramebuffer(NULL, 0, 0, NVGLU_NO_NVG_IMAGE | nvglFBFlags);
      nvglBlit = nvgswuCreateBlitter();
      painter.reset(new Painter(Painter::PAINT_GL | Painter::CACHE_IMAGES | Painter::ALIGN_SCISSOR));
      painter->setBackgroundColor(Color::TRANSPARENT_COLOR);
    }
    else
      painter.reset(new Painter(Painter::PAINT_SW | Painter::SW_BLIT_GL | Painter::CACHE_IMAGES | Painter::ALIGN_SCISSOR));
    painter->setAtlasTextThreshold(24 * gui->paintScale);  // 24px font is default for dialog titles
  }

  setWindowLayout(fbWidth, fbHeight);

  if(flyToPickResult) {
    // ensure marker is visible and hasn't been covered by opening panel
    Point scr;
    auto campos = map->getCameraPosition().setLngLat(pickResultCoord);
    bool onscr = map->lngLatToScreenPosition(campos.longitude, campos.latitude, &scr.x, &scr.y);
    bool underpanel = panelContainer->node->bounds().contains(scr/gui->paintScale);
    if(!onscr || underpanel) {
      if(!underpanel)
        campos.zoom = std::min(campos.zoom, 16.0f);
      gotoCameraPos(campos);
    }
    flyToPickResult = false;
  }

  // map rendering moved out of layoutAndDraw since object selection (which can trigger UI changes) occurs during render!
  bool mapdirty = platform->notifyRender();
  if(mapdirty) {
    auto now = std::chrono::high_resolution_clock::now();
    double currTime = std::chrono::duration<double>(now.time_since_epoch()).count();
    mapUpdate(currTime);
    //mapsWidget->redraw();  -- so we can draw unchanged UI over map
    scaleBar->redraw();  //if(!scaleBarPainter) {  }
  }

  FrameInfo::begin("UI update");
  painter->deviceRect = Rect::wh(fbWidth, fbHeight);
  Rect dirty = gui->layoutAndDraw(painter.get());
  FrameInfo::end("UI update");

  if(!mapdirty && !dirty.isValid())
    return false;

  bool draw = !noDraw || drawNextFrame;
  drawNextFrame = false;
  if(draw && mapsFB) {
    int prevFBO = nvgluBindFramebuffer(mapsFB);
    nvgluSetFramebufferSize(mapsFB, fbWidth, fbHeight, mapsFBFlags);
    //Rect scissor = mapsWidget->viewport*gui->paintScale;
    //nvgluSetScissor(0, 0, int(scissor.width() + 0.5), std::min(int(scissor.height() + 10), fbHeight));
    map->render();
    //nvgluSetScissor(0, 0, 0, 0);  // disable scissor
    nvgluBlitFramebuffer(nvglFB, prevFBO);  // MSAA resolve
  }
  else if(draw)
    map->render();

  // selection queries are processed by render(); if nothing selected, tapLocation will still be valid
  if(pickedMarkerId > 0) {
    if(pickedMarkerId == locMarker) {
      if(!mapsTracks->activeTrack)
        showPanel(infoPanel);
      setPickResult(currLocation.lngLat(), "Current location", "");
    }
    else
      sendMapEvent(tapIsLongPress ? MARKER_LONGPRESS : MARKER_PICKED);
  }
  else if(!std::isnan(tapLocation.longitude)) {

    if(tapIsLongPress) {
      // clear panel history unless editing track/route
      if(!mapsTracks->activeTrack)
        showPanel(infoPanel);
      setPickResult(tapLocation, "", "");
    }

    else {
      if(!panelHistory.empty() && panelHistory.back() == infoPanel)
        popPanel();  // closing info panel will clear pick result
      mapsTracks->tapEvent(tapLocation);
    }
  }
  // cleanup
  pickedMarkerId = 0;
  tapLocation = {NAN, NAN};
  tapIsLongPress = false;

  FrameInfo::begin("UI render");
  if(painter->usesGPU()) {
    if(nvglFB) {
      if(dirty.isValid()) {
        int prevFBO = nvgluBindFramebuffer(nvglFB);
        nvgluSetFramebufferSize(nvglFB, fbWidth, fbHeight, nvglFBFlags);
        if(dirty != painter->deviceRect)
          nvgluSetScissor(int(dirty.left), fbHeight - int(dirty.bottom), int(dirty.width()), int(dirty.height()));
        nvgluClear(nvgRGBA(0, 0, 0, 0));
        painter->endFrame();
        nvgluSetScissor(0, 0, 0, 0);  // disable scissor for blit
        nvgluBindFBO(prevFBO);
      }
      // have to use shader to blit because glBlitFramebuffer doesn't support blending
      if(draw) {
        nvgswuSetBlend(1);
        nvgswuBlitTex(nvglBlit, nvgluGetTexture(nvglFB), 0);
      }
    }
    else
      painter->endFrame();
  }
  else {  // nanovg_sw renderer
    if(dirty.isValid()) {
      painter->setBackgroundColor(Color::INVALID_COLOR);
      Rect clear = 2*dirty.width() > fbWidth ? Rect::ltrb(0, dirty.top, fbWidth, dirty.bottom) : dirty;
      painter->targetImage->fillRect(clear, 0);
      painter->endFrame();
    }
    // screen is stale after frames w/o drawing
    if(draw)
      painter->blitImageToScreen(noDraw ? painter->deviceRect : dirty, true);
  }
  FrameInfo::end("UI render");
  return true;
}

// Platform layer (ugui/platforms) and appMain(); per-platform MapsApp hooks are below for Linux, in
//  app/<platform>/ for others

static PlatformWindow* platformWin = NULL;

// Tangram platform requests render
void TANGRAM_WakeEventLoop() { PLATFORM_WakeEventLoop(); }

#if PLATFORM_DESKTOP
#include <climits>  // INT_MIN
#include "usvg/svgwriter.h"
#include "util/yamlPath.h"
#endif

#if PLATFORM_LINUX
#include <unistd.h>  // symlink()
#include <malloc.h>  // malloc_trim()
#include "linuxPlatform.h"
#include "gl.h"  // Tangram::GL::bindFramebuffer
#include <GL/gl.h>  // glReadPixels, etc. for screenshots
#include <GL/glext.h>
#include "stb_image_write.h"  // for screenshots

bool MapsApp::openURL(const char* url) { return platformOpenURL(url); }
void MapsApp::notifyStatusBarBG(bool) {}
void MapsApp::setSensorsEnabled(int sensors) {}
void MapsApp::setServiceState(int state, float intervalSec, float minDist) {}
void MapsApp::updateServiceNotification(const char* text, int64_t startMs) {}
void MapsApp::getSafeAreaInsets(float *top, float *bottom) { *top = 0; *bottom = 0; }
void MapsApp::extractAssets(const char*) {}

// spent more time trying to get xwd, maim, scrot, etc. working than it took to write this
// save frame (or region w/ top left x, y; w <= 0 for whole window) as PNG from back buffer (before swap; used by
//  automation) or front buffer (after swap; not supported by all drivers, e.g. black image w/ Xvfb + llvmpipe)
static bool screenshotPng(const char* path, int x, int y, int w, int h, bool front)
{
  int winw = 0, winh = 0;
  SDL_GetWindowSize(platformWin, &winw, &winh);
  if(w <= 0 || h <= 0) { x = 0; y = 0; w = winw; h = winh; }
  if(x < 0 || y < 0 || x + w > winw || y + h > winh) { return false; }
  int stride = (3*w + 0x3) & ~0x3;  // initial value of GL_PACK_ALIGNMENT is 4
  std::vector<unsigned char> pixels(stride*h);
  GLint prevReadFB = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFB);
  Tangram::GL::bindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  // reading front buffer gets MSAA resolve ... in general reading front buffer not guaranteed to work
  glReadBuffer(front ? GL_FRONT : GL_BACK);
  // GL_RGB, not GL_RGBA (alpha channel not allowed in screenshots)
  glReadPixels(x, winh - y - h, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
  glReadBuffer(GL_BACK);
  Tangram::GL::bindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
  stbi_flip_vertically_on_write(1);
  bool ok = stbi_write_png(path, w, h, 3, pixels.data(), stride) != 0;
  stbi_flip_vertically_on_write(0);
  if(ok) { PLATFORM_LOG("Screenshot written to %s\n", path); }
  return ok;
}

// for automation: called from MapsApp::automationPoll() before buffer swap, after frame is drawn
bool screenshotPng(const char* path, int x, int y, int w, int h)
{
  return screenshotPng(path, x, y, w, h, false);
}

// test mode (w/ --automation): private folder for config, sources, cache, etc. w/ symlinks to resources, so
//  nothing is shared w/ normal setup; temp folder (deleted on exit) unless --test-dir given
static std::string tempTestDir;

// rm -r w/o following symlinks (unlike removeDir(), which would recurse into linked resource folders)
static bool removeTree(const std::string& path)
{
  struct stat st;
  if(lstat(path.c_str(), &st) != 0) { return false; }
  if(S_ISDIR(st.st_mode)) {
    for(std::string child : lsDirectory(FSPath(path))) {
      // lsDirectory() appends '/' to dirs (incl. symlinks to dirs), and lstat("link/") follows the link
      while(!child.empty() && child.back() == '/') { child.pop_back(); }
      removeTree(path + "/" + child);
    }
    return rmdir(path.c_str()) == 0;
  }
  return unlink(path.c_str()) == 0;
}

// hardcoding resources to symlink is obviously not ideal...
static const char* linkedResources[] =
    {"config.default.yaml", "mapsources.default.yaml", "plugins", "res", "scenes", "shared"};

static void initBaseDir(const char* exepath, const std::string* testDir)
{
  MapsApp::baseDir = canonicalPath("./");
  if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists()) {
    if(exepath)
      MapsApp::baseDir = canonicalPath(FSPath(exepath).parentPath());
    if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists())
      MapsApp::baseDir = canonicalPath(FSPath(MapsApp::baseDir, "../../assets/"));
  }

  if(testDir) {
    std::string dir = *testDir;
    if(dir.empty()) {
      const char* tmp = getenv("TMPDIR");
      std::string tmpl = std::string(tmp && tmp[0] ? tmp : "/tmp") + "/ascend-test-XXXXXX";
      if(!mkdtemp(&tmpl[0])) { LOGE("Unable to create test folder %s", tmpl.c_str()); exit(1); }
      dir = tempTestDir = tmpl;
    }
    else if(!createPath(FSPath(dir, ""))) { LOGE("Unable to create test folder %s", dir.c_str()); exit(1); }
    FSPath base(MapsApp::baseDir), test(canonicalPath(FSPath(dir, "")));
    for(const char* l : linkedResources) {
      struct stat st;
      if(lstat(test.child(l).c_str(), &st) == 0) { continue; }  // existing test folder
      if(symlink(base.child(l).c_str(), test.child(l).c_str()) != 0) {
        LOGE("Unable to create symlink %s", test.child(l).c_str());
        exit(1);
      }
    }
    MapsApp::baseDir = FSPath(test.path, "").path;
    PLATFORM_LOG("Test mode: using %s\n", MapsApp::baseDir.c_str());
    return;
  }

  // if config.yaml already exists in base dir, use that
  if(FSPath(MapsApp::baseDir, "config.yaml").exists()) { return; }

  // use $HOME/.config/ascend
  const char* env_home = getenv("HOME");
  if(!env_home || !env_home[0]) { return; }
  FSPath xdgcfg(env_home, ".config/Ascend/");
  if(!createPath(xdgcfg)) { return; }
  if(!xdgcfg.child("config.default.yaml").exists()) {
    FSPath base(MapsApp::baseDir);
    for(const char* l : linkedResources) {
      if(symlink(base.child(l).c_str(), xdgcfg.child(l).c_str()) != 0) { return; }  // abort on error
    }
  }
  MapsApp::baseDir = xdgcfg.path;
}

#elif PLATFORM_WIN
#include <glad/glad.h>
#include <windows.h>  // wglMakeCurrent
#include "windowsPlatform.h"

static void initBaseDir(const char* exepath, const std::string* testDir)
{
  MapsApp::baseDir = canonicalPath("./");
  if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists()) {
    if(exepath)
      MapsApp::baseDir = canonicalPath(FSPath(exepath).parentPath());
    if(!FSPath(MapsApp::baseDir, "config.default.yaml").exists())
      MapsApp::baseDir = canonicalPath(FSPath(MapsApp::baseDir, "../../assets/"));
  }
  if(testDir) { LOGE("Test mode (--automation) not supported on Windows"); }
}
#elif PLATFORM_IOS
#include "ugui/platforms/iosApp.h"

namespace Tangram {
Platform* createiOSPlatform();  // iosPlatform.h is an Objective-C header
}
#endif

// app lifecycle events (mobile) are dispatched synchronously by platform (e.g., must stop drawing before
//  entering background)
static void appEventHandler(SDL_Event* event)
{
  if(event->type == SDL_APP_WILLENTERBACKGROUND) {
    if(MapsApp::inst) { MapsApp::inst->onSuspend(); }
  }
  else if(event->type == SDL_APP_DIDENTERFOREGROUND) {
    if(MapsApp::inst) { MapsApp::inst->onResume(); }
  }
  else if(event->type == SDL_APP_TERMINATING)
    MapsApp::runApplication = false;
#if PLATFORM_DESKTOP
  else if(event->type == SDL_DROPFILE) {
    if(MapsApp::inst) { MapsApp::inst->onFileDropped(std::make_unique<DesktopFile>(event->drop.file)); }
    free(event->drop.file);
  }
#endif
  else if(event->type < SDL_APP_TERMINATING || event->type > SDL_APP_DIDENTERFOREGROUND)
    MapsApp::sdlEvent(event);
}

int appMain(int argc, char* argv[])
{
  WindowPos winpos = {0, 0, 0, 0, 0, -1};
  int swapint = 0;
#if PLATFORM_DESKTOP
#if PLATFORM_WIN
  winLogToConsole = attachParentConsole();  // printing to old console is slow, but Powershell is fine
  Tangram::WindowsPlatform::logToConsole = winLogToConsole;
#endif
  // --automation <path> (UI automation, see automation.cpp; implies test mode) and --test-dir <dir> (folder for
  //  test mode instead of temp folder) must be handled before config is loaded
  std::string automationPath, testDir;
  std::vector<const char*> args;
  for(int argi = 1; argi < argc; ++argi) {
    if(argi + 1 < argc && strcmp(argv[argi], "--automation") == 0) { automationPath = argv[++argi]; }
    else if(argi + 1 < argc && strcmp(argv[argi], "--test-dir") == 0) { testDir = argv[++argi]; }
    else { args.push_back(argv[argi]); }
  }
  if(!automationPath.empty() && !MapsApp::startAutomationFn) {
    PLATFORM_LOG("UI automation not included in this build\n");
    automationPath.clear();
  }
  initBaseDir(argc > 0 ? argv[0] : NULL, automationPath.empty() ? NULL : &testDir);
  MapsApp::loadConfig("");

  // command line args: --<config path> <value>, e.g. --view.zoom 12; values starting w/ [ or { are parsed as
  //  YAML flow collections, e.g. --ui.position "[0, 0, 800, 900]"
  for(size_t argi = 0; argi + 1 < args.size(); argi += 2) {
    YAML::Node* node = NULL;
    if(strncmp(args[argi], "--", 2) == 0 &&
        (node = Tangram::YamlPath(std::string("+") + (args[argi] + 2)).get(MapsApp::config))) {
      const char* val = args[argi+1];
      if(val[0] == '[' || val[0] == '{') { *node = YAML::parse(val); }
      else { *node = val; }
    }
    else
      LOGE("Unknown command line argument: %s", args[argi]);
  }

  // window position: [x, y, width, height, maximized, display], x, y relative to display; display defaults to
  //  primary (e.g. for old [x, y, width, height] setting); platform resets position if it doesn't fit display;
  //  old Windows setting [left, top, right, bottom, maximized] (outer window rect) is ignored
  const YAML::Node& posYaml = MapsApp::cfg()["ui"]["position"];
  if(posYaml.size() == 4 || posYaml.size() >= 6) {
    winpos.x = posYaml[0].as<int>(0);
    winpos.y = posYaml[1].as<int>(0);
    winpos.w = posYaml[2].as<int>(0);
    winpos.h = posYaml[3].as<int>(0);
  }
  if(posYaml.size() >= 6) {
    winpos.maximized = posYaml[4].as<int>(0);
    winpos.display = posYaml[5].as<int>(-1);
  }
  // gl_swap_interval (for debugging): 0 to not set swap interval (driver default); default is adaptive vsync
  //  if available
  swapint = MapsApp::cfg()["gl_swap_interval"].as<int>(INT_MIN);
#elif PLATFORM_IOS
  // documents folder for config, cache, etc.; platform sets working dir to app bundle
  MapsApp::baseDir = FSPath(getenv("HOME"), "Documents/").path;
  MapsApp::loadConfig(FSPath(canonicalPath("./"), "assets/").c_str());
#elif PLATFORM_ANDROID
  // MapsApp::baseDir, config, and MapsApp::platform are set up by MapsLib.init() (androidApp.cpp), which runs
  //  before app thread is started
#endif

  // no historical touch points, as before (not tested w/ gestures), except Windows pen history (always used)
  int flags = PlatformConfig::USE_GL | PlatformConfig::GL_SHARED_CTX | (swapint ? PlatformConfig::GL_VSYNC : 0)
      | (PLATFORM_WIN ? 0 : PlatformConfig::NO_TOUCH_HISTORY);
#ifdef MAPS_TANGRAM_FBO
  int msaa = 0;
#else
  int msaa = MapsApp::cfg()["tangram"]["msaa_samples"].as<int>(4);
#endif
  PlatformConfig platformCfg = {"Ascend Maps", "Ascend", winpos, flags, msaa, swapint == INT_MIN ? 0 : swapint};
  platformWin = platformInit(platformCfg);
  if(!platformWin || !(platformCfg.flags & PlatformConfig::USE_GL)) {
    // Tangram requires OpenGL; platform falls back to SW rendering if GL setup fails
    platformMessageBox("Error", "Unable to create OpenGL window.");
    if(platformWin) { platformShutdown(); }
    return -1;
  }
#if PLATFORM_WIN
  // platform creates GL context, but app must load GL fns
  if(!gladLoadGL()) {
    platformMessageBox("Error", "Unable to load OpenGL functions.");
    platformShutdown();
    return -1;
  }
#endif

  // offscreen worker for 3D terrain
  if(platformCfg.flags & PlatformConfig::GL_SHARED_CTX) {
    auto offscreenWorker = std::make_unique<Tangram::AsyncWorker>("Ascend offscreen GL worker");
    offscreenWorker->enqueue([](){ platformMakeSharedGLContextCurrent(true); });
    Tangram::ElevationManager::offscreenWorker = std::move(offscreenWorker);
  }
  else
    LOGE("Unable to create shared GL context for offscreen worker");

#if PLATFORM_DESKTOP
  // file dialog setup
  if(NFD_Init() != NFD_OKAY)
    LOGE("NFD_Init error: %s", NFD_GetError());

  // DPI: ignore physical size of screen - larger screen is typically further away
  SDL_Rect dispBounds = {0, 0, 0, 0};
  SDL_GetDisplayBounds(SDL_GetWindowDisplayIndex(platformWin), &dispBounds);
  Tangram::UrlClient::Options urlOptions;
  urlOptions.maxHttpVersion = MapsApp::cfg()["storage"]["http_version"].as<uint32_t>(urlOptions.maxHttpVersion);
#if PLATFORM_WIN
  float dpi = dispBounds.w > 0 ? std::max(dispBounds.w, dispBounds.h)/11.2f : 160;
  MapsApp::platform = new Tangram::WindowsPlatform(urlOptions);
#else
  float dpi = dispBounds.w > 0 ? dispBounds.w/12.0f : 160;
  MapsApp::platform = new Tangram::LinuxPlatform(urlOptions);
#endif
#else
  float dpi = 0;
  SDL_GetDisplayDPI(0, &dpi, NULL, NULL);
#if PLATFORM_IOS
  MapsApp::platform = Tangram::createiOSPlatform();
#endif
#endif

  // MapsApp setup
  MapsApp* app = new MapsApp(MapsApp::platform);
  app->setDpi(dpi);
  app->createGUI(platformWin);
  platformSetEventHandler(appEventHandler);

#if PLATFORM_IOS
  // docs say ~/Library/Caches can be cleared by iOS, so tiles should not be stored there!
  iosPlatform_excludeFromBackup("cache");
  iosPlatform_excludeFromBackup("fts1.sqlite");
#elif PLATFORM_DESKTOP

  static bool takeScreenshot = false;
  app->win->addHandler([&](SvgGui*, SDL_Event* event){
    if(event->type == SDL_KEYDOWN) {
      if(event->key.keysym.sym == SDLK_q && event->key.keysym.mod & KMOD_CTRL)
        MapsApp::runApplication = false;
      else if(event->key.keysym.sym == SDLK_F5) {
#if PLATFORM_LINUX
        if((event->key.keysym.mod & KMOD_CTRL) && (event->key.keysym.mod & KMOD_SHIFT)) {
          malloc_trim(0);
          PLATFORM_LOG("Ran malloc_trim(0)\n");
        }
        else
#endif
        {
          app->mapsSources->reload();
          app->pluginManager->reload();
          app->loadSceneFile();  // reload scene
        }
      }
      else if(event->key.keysym.sym == SDLK_PRINTSCREEN) {
        // testing/debugging stuff
        if((event->key.keysym.mod & KMOD_CTRL) && (event->key.keysym.mod & KMOD_SHIFT))
          MapsApp::gui->pushUserEvent(SvgGui::KEYBOARD_HIDDEN, 0);  // can't use a menu item for this obviously
        else if(event->key.keysym.mod & KMOD_CTRL)
          SvgGui::debugDirty = !SvgGui::debugDirty;
#if PLATFORM_LINUX
        else if(event->key.keysym.mod & KMOD_SHIFT) {
          takeScreenshot = true;  // after next frame
          MapsApp::platform->requestRender();
        }
#endif
        else
          SvgGui::debugLayout = true;
      }
      else
        return false;
    }
    else if(event->type == SDL_QUIT)
      MapsApp::runApplication = false;
    else
      return false;
    return true;
  });

  app->mapsOffline->resumeDownloads();

  app->mapsSources->rebuildSource(app->config["sources"]["last_source"].Scalar());

#if PLATFORM_LINUX
#ifndef NDEBUG
  app->updateLocation(Location{0, 37.777, -122.434, 0, 100, 0, NAN, 0, NAN, 0});
  app->updateOrientation(0, M_PI/2, 0, 0);
#endif
  app->updateGpsStatus(10, 10);  // turn location maker blue
#endif
#if PLATFORM_WIN
  // calling wglMakeCurrent() for other context on offscreen thread breaks rendering on main thread unless
  //  we call wglMakeCurrent again at least once, even though wglGetCurrentContext() reports no change.
  // Happens even if other context is not shared! ... looks like it could be a VMware GL issue
  wglMakeCurrent(wglGetCurrentDC(), wglGetCurrentContext());
#endif

  if(!automationPath.empty()) { MapsApp::startAutomationFn(automationPath); }
#endif

  // main loop
  // Windows: don't wait for events if continuous rendering is needed (e.g. animated styles)
  while(MapsApp::runApplication && platformProcessEvents(!PLATFORM_WIN || !app->needsRender())) {
    int fbWidth = 0, fbHeight = 0;
    SDL_GetWindowSize(platformWin, &fbWidth, &fbHeight);
    bool skipSwap = MapsApp::noDraw && !MapsApp::drawNextFrame;  // drawFrame() clears drawNextFrame
    // no surface on Android while app is in background, but app keeps running (e.g. for track recording)
    bool frameDrawn = fbWidth > 0 && fbHeight > 0 && app->drawFrame(fbWidth, fbHeight);
    // after drawFrame() so view complete check sees new map state, and before swap so screenshot can read the
    //  new frame from back buffer
    if(MapsApp::automationPoll)
      MapsApp::automationPoll(frameDrawn);
    if(frameDrawn && !skipSwap)
      platformPresent();
#if PLATFORM_ANDROID
    // app not fully initialized until after first frame
    if(frameDrawn && !androidInitialQuery.empty()) {
      app->mapsSearch->doSearch(androidInitialQuery);
      androidInitialQuery.clear();
    }
#endif

#if PLATFORM_DESKTOP
#if PLATFORM_LINUX
    if(takeScreenshot) {
      screenshotPng((std::to_string(mSecSinceEpoch()/1000) + ".png").c_str(), 0, 0, 0, 0, true);
      takeScreenshot = false;
    }
#endif
    if(SvgGui::debugLayout) {
      FileStream strm("debug_layout.svg", "wb");
      SvgWriter::DEBUG_CSS_STYLE = true;
      SvgWriter::save(app->win->modalOrSelf()->documentNode(), strm);
      SvgWriter::DEBUG_CSS_STYLE = false;
      PLATFORM_LOG("Post-layout SVG written to debug_layout.svg\n");
      SvgGui::debugLayout = false;
    }
#endif
  }

#if PLATFORM_DESKTOP
  // save window position
  WindowPos pos = platformGetWindowPos();
  app->config["ui"]["position"] = YAML::Array({pos.x, pos.y, pos.w, pos.h, pos.maximized, pos.display});
#endif

  app->onSuspend();
  platformSetEventHandler(NULL);
  delete app;
#if PLATFORM_DESKTOP
  NFD_Quit();
#endif

  auto offscreenWorker = std::move(Tangram::ElevationManager::offscreenWorker);
  if(offscreenWorker) {
    offscreenWorker->enqueue([](){
      Tangram::ElevationManager::shutdown();
      platformMakeSharedGLContextCurrent(false);
    });
    offscreenWorker->waitForCompletion();
    offscreenWorker.reset();  // wait for thread exit
  }
  platformShutdown();

#if PLATFORM_LINUX
  if(!tempTestDir.empty()) { removeTree(tempTestDir); }
#endif
  return 0;
}
