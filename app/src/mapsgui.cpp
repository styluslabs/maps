#include "mapsgui.h"
#include "mapsapp.h"
#include "automation.h"
#include "debug/textDisplay.h"
#include "util/mapProjection.h"
#include "scene/scene.h"
#include "util.h"
#include "touchhandler.h"
#include "bookmarks.h"
#include "tracks.h"
#include "mapsearch.h"
#include "mapsources.h"
#include "plugins.h"
#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"
#include "usvg/svgpainter.h"
#include "usvg/svgparser.h"
#include "mapwidgets.h"
#include "resources.h"
#include <fstream>
#if PLATFORM_IOS
#include "../ios/iosApp.h"
#endif

static Tooltips tooltipsInst;

class MapsWidget : public Widget
{
public:
  MapsWidget(MapsApp* _app, MapsGui* _ui);

  void draw(SvgPainter* svgp) const override;
  Rect bounds(SvgPainter* svgp) const override;
  Rect dirtyRect() const override;

  MapsApp* app;
  MapsGui* ui;
  Rect viewport;
};

MapsWidget::MapsWidget(MapsApp* _app, MapsGui* _ui) : Widget(new SvgCustomNode), app(_app), ui(_ui)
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

      auto margins = ui->currLayout->node->hasClass("window-layout-narrow") ?
            glm::vec4(ui->topInset, 0, (h - desth)/pxscale + 10, 0) :
            glm::vec4(0, 0, 0, ui->getPanelWidth()+20);  // TRBL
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

MapsGui::MapsGui(MapsApp* _app) : app(_app), gui(MapsApp::gui) {}

MapsGui::~MapsGui() {}

Rect MapsGui::getMapViewport() const
{
  return mapsWidget->node->bounds().toSize()*gui->paintScale;
}

bool MapsGui::isPanelVisible() const { return panelContainer->isVisible(); }

Rect MapsGui::panelBounds() const { return panelContainer->node->bounds(); }

int MapsGui::splitSize() const { return int(panelSplitter->currSize); }

void MapsGui::onMapUpdate(const CameraPosition& cpos, float progress)
{
  reorientBtn->setVisible(cpos.tilt != 0 || cpos.rotation != 0);
  SvgNode* iconNode = reorientBtn->containerNode()->selectFirst(".icon");
  auto tf = Transform2D::rotating(cpos.rotation);
  if(tf != iconNode->getTransform())
    iconNode->setTransform(tf);

  // update progress indicator (shown if still loading tiles after 1 sec)
  currProgress = progress;
  if(currProgress >= 0 && currProgress < 1) {  // < 0 should not be possible ...
    if(progressWidget->isVisible())
      progressWidget->setProgress(currProgress);
    else if(!progressTimer) {
      progressTimer = gui->setTimer(1000, win, progressTimer, [this](){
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
}

void MapsGui::setAttribution(const std::string& credits)
{
  attribText->setText(credits.c_str());
  attribText->setVisible(true);
}

void MapsGui::hideAttribution()
{
  if(attribText->isVisible())
    attribText->setVisible(false);
}

void MapsGui::redrawScaleBar() { scaleBar->redraw(); }

void MapsGui::setGpsStatus(int satsVisible, int satsUsed)
{
  // only show if no fix yet; satsVisible < 0 if GPS disabled
  gpsStatusBtn->setVisible(satsUsed < 1 && satsVisible >= 0);
  if(satsUsed < 1 && satsVisible >= 0)
    gpsStatusBtn->setText(fstring("%d", satsVisible).c_str());  //"%d/%d", satsUsed
}

void MapsGui::setSensorsEnabled(bool enabled)
{
  enableGPSBtn->setChecked(enabled);
  recenterBtn->setIcon(MapsApp::uiIcon(enabled ? "gps-location" : "gps-location-off"));
}

void MapsGui::setFollow(bool follow)
{
  recenterBtn->setIcon(MapsApp::uiIcon(follow ? "nav-arrow" : "gps-location"));
  followGPSBtn->setChecked(follow);
}

void MapsGui::setTerrain3DChecked(bool checked) { terrain3dCb->setChecked(checked); }

void MapsGui::showPlaceInfo(LngLat pos, const std::string& namestr, const std::string& placetype,
    const YAML::Node& json)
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


  // show place info panel
  gui->deleteContents(infoContent);  //, ".listitem");
  Widget* item = new Widget(placeInfoProto->clone());
  infoContent->addWidget(item);

  showPanel(infoPanel, true);
  //Widget* minbtn = infoPanel->selectFirst(".minimize-btn");
  //if(minbtn) minbtn->setVisible(panelHistory.size() > 1);

  // actions toolbar
  Toolbar* toolbar = createToolbar();
  app->mapsBookmarks->addPlaceActions(toolbar);
  app->mapsTracks->addPlaceActions(toolbar);
  if(app->currLocPlaceInfo) {
    Button* followBtn = createActionbutton(MapsApp::uiIcon("nav-arrow"), "Follow");
    followBtn->onClicked = [=](){ app->toggleFollow(); };  //followBtn->setChecked(followState != NO_FOLLOW); };
    //followBtn->setChecked(followState != NO_FOLLOW);
    toolbar->addWidget(followBtn);
  }
  toolbar->addWidget(createStretch());

  if(json["osm_id"] && json["osm_type"].Scalar() != "node") {
    Button* showBoundsBtn = createActionbutton(MapsApp::uiIcon("border-dashed"), "Show Border");
    std::string osmId = json["osm_id"].Scalar();
    showBoundsBtn->onClicked = [this, osmId](){ app->showPlaceBorder(osmId, false); };
    Menu* showBoundsMenu = createMenu(Menu::VERT, false);
    showBoundsMenu->addItem("Show persistent", [this, osmId]() { app->showPlaceBorder(osmId, true); });
    showBoundsBtn->addWidget(showBoundsMenu);
    setupLongPressMenu(showBoundsBtn, showBoundsMenu);
    toolbar->addWidget(showBoundsBtn);
  }

  Button* shareLocBtn = createActionbutton(MapsApp::uiIcon("share"), "Share");
  std::string coordstr = lngLatToStr(pos);
  Menu* shareLocMenu = createMenu(Menu::VERT_LEFT, false);
  shareLocBtn->setMenu(shareLocMenu);
#if PLATFORM_ANDROID
  // system shows picker if multiple apps (incl. us) handle geo: and no default set
  std::string geouri = fstring("geo:%.7f,%.7f?q=%.7f,%.7f(%s)", pos.latitude, pos.longitude,
      pos.latitude, pos.longitude, Url::escapeReservedCharacters(namestr).c_str());
  shareLocMenu->addItem("Open in...", [geouri](){ platformOpenURL(geouri.c_str()); });
#endif
  shareLocMenu->addItem("Copy name", [namestr]() { SDL_SetClipboardText(namestr.c_str()); });
  shareLocMenu->addItem("Copy coordinates", [coordstr]() { SDL_SetClipboardText(coordstr.c_str()); });
  toolbar->addWidget(shareLocBtn);
  toolbar->node->addClass("action-bar");

  item->selectFirst(".action-container")->addWidget(toolbar);

  real titlewidth = getPanelWidth() - 60;  // must be done before setText!
  TextLabel* titlelabel = static_cast<TextLabel*>(infoPanel->selectFirst(".panel-title"));
  titlelabel->setText(namestr.c_str());
  titlelabel->setText(SvgPainter::breakText(static_cast<SvgText*>(titlelabel->node), titlewidth).c_str());

  app->mapsBookmarks->setPlaceInfoSection(app->pickResultOsmId, pos);

  if(app->currLocPlaceInfo) {
    item->selectFirst(".place-info-row")->setVisible(false);
    item->selectFirst(".currloc-info-row")->setVisible(true);
    updateLocPlaceInfo();
    return;
  }

  Widget* distwdgt = item->selectFirst(".dist-text");
  Widget* diricon = item->selectFirst(".direction-icon");
  if(distwdgt && diricon) {
    double dist = lngLatDist(app->currLocation.lngLat(), pos);
    double bearing = lngLatBearing(app->currLocation.lngLat(), pos);
    SvgUse* icon = static_cast<SvgUse*>(diricon->node);
    if(icon)
      icon->setTransform(Transform2D::rotating(bearing, icon->viewport().center()));
    diricon->setVisible(app->hasLocation() && dist < MapProjection::EARTH_CIRCUMFERENCE_METERS/1000/4);
    distwdgt->setVisible(app->hasLocation());
    distwdgt->setText(MapsApp::distKmToStr(dist, 2, 4).c_str());
  }

  // show place type
  TextLabel* placeLabel = new TextLabel(item->containerNode()->selectFirst(".place-text"));
  if(!placetype.empty())
    placeLabel->setText(placetype.c_str());

   auto elevFn = [this](double elev){
    Widget* elevWidget = infoContent->selectFirst(".elevation-text");
    if(elevWidget) {
      elevWidget->setText(MapsApp::elevToStr(elev).c_str());
      infoContent->selectFirst(".elevation-icon")->setVisible(true);  //elevWidget->setVisible(true);
    }
  };

  if(const auto& ele = json["ele"])
    elevFn(ele.as<double>());
  else
    app->getElevation(pos, elevFn);

  Widget* infoSection = infoContent->selectFirst(".info-section");
  if(!app->pluginManager->placeFns.empty()) {  // !osmid.empty() &&
    std::vector<std::string> cproviders = {"None"};
    for(auto& fn : app->pluginManager->placeFns)
      cproviders.push_back(fn.title.c_str());

    ComboBox* providerSel = createComboBox(cproviders);
    providerSel->setIndex(placeInfoProviderIdx);
    providerSel->onChanged = [=](const char*){
      placeInfoProviderIdx = providerSel->index();
      gui->deleteContents(infoContent->selectFirst(".info-section"), ".listitem");
      if(placeInfoProviderIdx > 0)
        app->pluginManager->jsPlaceInfo(placeInfoProviderIdx - 1, app->pickResultProps, app->pickResultCoord);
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
}

void MapsGui::placeInfoPluginError(const char* err)
{
  Button* retryBtn = createToolbutton(MapsApp::uiIcon("retry"), "Retry", true);
  retryBtn->onClicked = [=](){
    gui->deleteContents(infoContent->selectFirst(".info-section"), ".listitem");
    app->pluginManager->jsPlaceInfo(placeInfoProviderIdx - 1, app->pickResultProps, app->pickResultCoord);
    retryBtn->setVisible(false);
  };
  infoContent->selectFirst(".info-section")->addWidget(retryBtn);
}

void MapsGui::addPlaceInfo(const char* icon, const char* title, const char* value)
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
          platformOpenURL(a->getStringAttr("href", a->getStringAttr("xlink:href")));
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
        if(app->pickResultStepper) {
          if(gui->prevFingerPos.x < bbox.left + 50) { app->pickResultStepper(-1); return; }
          if(gui->prevFingerPos.x > bbox.right - 50) { app->pickResultStepper(1); return; }
        }
        platformOpenURL(imgnode->m_linkStr.c_str());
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

void MapsGui::updateLocPlaceInfo()
{
  const Location& currLocation = app->currLocation;
  SvgText* coordnode = static_cast<SvgText*>(infoContent->containerNode()->selectFirst(".lnglat-text"));
  std::string locstr = lngLatToStr(currLocation.lngLat());
  if(currLocation.poserr > 0)
    locstr += fstring(u8" (\u00B1%.0f m)", currLocation.poserr);
  // m/s -> kph or mph
  if(!std::isnan(currLocation.spd))
    locstr += MapsApp::metricUnits ? fstring(" %.1f km/h", currLocation.spd*3.6)
        : fstring(" %.1f mph", currLocation.spd*2.23694);
  if(coordnode)
    coordnode->setText(locstr.c_str());

  SvgText* elevnode = static_cast<SvgText*>(infoContent->containerNode()->selectFirst(".currloc-elevation-text"));
  double elev = currLocation.alt;
  if(elevnode)
    elevnode->setText(MapsApp::elevToStr(elev).c_str());
}

int MapsGui::getPanelWidth() const
{
  //Widget* w = panelContainer->isVisible() ? panelContainer : mainTbContainer;
  return int(mainTbContainer->node->bounds().width() + 0.5);
}

void MapsGui::populateColorPickerMenu()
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

  for(size_t ii = 0; ii < std::min(size_t(15), MapsApp::markerColors.size()); ++ii) {
    Color color = MapsApp::markerColors[ii];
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

Button* MapsGui::addUndeleteItem(const std::string& title, const SvgNode* icon, std::function<void()> callback)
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

void MapsGui::setWindowLayout(int fbWidth, int fbHeight)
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

void MapsGui::createGUI(SDL_Window* sdlWin)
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
  app->win.reset(new Window(winnode));
  win = app->win.get();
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
      // platform gives insets in pixels (0 on desktop)
      float statusBarH = 0;
      platformGetSafeAreaInsets(&statusBarH, &bottomInset, NULL, NULL);
      statusBarH /= MapsApp::gui->paintScale;
      bottomInset /= MapsApp::gui->paintScale;
#if PLATFORM_ANDROID
      // narrow layout: fixed top inset; bottom inset at least 16
      topInset = 30;
      bottomInset = std::max(16.f, bottomInset);
#else
      topInset = statusBarH;
#endif
      if(bottomInset > 0) {
        static_cast<SvgRect*>(bottomPadding->node)->setRect(Rect::wh(20, bottomInset));
#if PLATFORM_ANDROID  // need to test on newer iPhone
        mainTbContNarrow->setMargins(0, 20, std::max(16.f, bottomInset), 20);
#endif
      }
#if PLATFORM_ANDROID
      // wide layout: keep floating toolbar clear of status bar (e.g. unfolded foldable, landscape phone)
      panelLayoutWide->setMargins(statusBarH > 20 ? statusBarH + 4 : 20, 0, 0, 20);
#elif PLATFORM_IOS
      // wide layout: clear status bar (iPad; iPhone hides it in landscape); fixed left margin clears notch on
      //  either side (left inset isn't updated when rotating 180 deg since size doesn't change)
      panelLayoutWide->setMargins(statusBarH > 8 ? statusBarH + 4 : 12, 0, 0, 50);
#endif
      return true;
    }
    if(event->type == SDL_KEYDOWN) {
      // testing/debugging shortcuts (dev builds, see DevHooks::onKey())
      if(MapsApp::devHooks && MapsApp::devHooks->onKey(event))
        return true;
      if(event->key.keysym.sym == SDLK_ESCAPE || event->key.keysym.sym == SDLK_AC_BACK) {
        // Android won't let us disable back gesture, but we can just swallow events making it a no-op!
        if(!MapsApp::cfg()["ui"]["enable_back_key"].as<bool>(true)) {}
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
        if(app->pickResultStepper) {
          app->pickResultStepper(event->key.keysym.sym == SDLK_LEFT ? -1 : 1);
        }
        return true;
      }
#if PLATFORM_DESKTOP
      else if(event->key.keysym.sym == SDLK_q && event->key.keysym.mod & KMOD_CTRL) {
        MapsApp::runApplication = false;
        return true;
      }
      else if(event->key.keysym.sym == SDLK_F5) {
        app->mapsSources->reload();
        app->pluginManager->reload();
        app->loadSceneFile();  // reload scene
        return true;
      }
#endif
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
  panelSplitter->setSplitSize(MapsApp::cfg()["ui"]["split_size"].as<int>(350));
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

  customColorDialog.reset(new ManageColorsDialog(MapsApp::markerColors));
  customColorDialog->onColorListChanged = [this](){
    populateColorPickerMenu();
    auto& node = MapsApp::config["colors"] = YAML::Array();  //YAML::NodeType::Sequence);
    for(Color& color : MapsApp::markerColors)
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
    if(event->type == MapsGui::PANEL_CLOSED)
      app->clearPickResult();
    return false;
  });

  // toolbar w/ buttons for search, bookmarks, tracks, sources
  mainToolbar = createMenubar();  //createToolbar();
  mainToolbar->node->addClass("main-toolbar");
  mainToolbar->selectFirst(".child-container")->node->setAttribute("justify-content", "space-between");
  mainToolbar->selectFirst(".child-container")->setMargins(0, 10);
  Button* searchBtn = app->mapsSearch->createPanel();
  Button* bkmkBtn = app->mapsBookmarks->createPanel();
  Button* tracksBtn = app->mapsTracks->createPanel();
  Button* sourcesBtn = app->mapsSources->createPanel();
  Button* pluginBtn = app->pluginManager->createPanel();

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
    app->setMetricUnits(!MapsApp::metricUnits);
    metricCb->setChecked(MapsApp::metricUnits);
    while(!panelHistory.empty()) popPanel();  // to force update of panels
  };
  metricCb->setChecked(MapsApp::metricUnits);
  overflowMenu->addItem(metricCb);

  terrain3dCb = createCheckBoxMenuItem("3D terrain");
  terrain3dCb->onClicked = [=](){ app->setTerrain3D(!MapsApp::terrain3D); };
  terrain3dCb->setChecked(MapsApp::terrain3D);
  overflowMenu->addItem(terrain3dCb);

  Button* themeCb = createCheckBoxMenuItem("Light theme");
  themeCb->onClicked = [=](){
    bool light = !themeCb->checked();
    themeCb->setChecked(light);
    MapsApp::config["ui"]["theme"] = light ? "light" : "dark";
    SvgCssStylesheet* ss = createStylesheet(light);
    gui->setWindowStylesheet(std::unique_ptr<SvgCssStylesheet>(ss));
  };
  overflowMenu->addItem(themeCb);

  undeleteMenu = createMenu(Menu::HORZ);
  overflowMenu->addSubmenu("Undelete", undeleteMenu);
  undeleteMenu->parent()->setVisible(false);  // hidden when empty

  addDebugMenus(overflowMenu);

  mainToolbar->addButton(overflowBtn);

  // map widget and floating btns
  mapsWidget = new MapsWidget(app, this);
  mapsWidget->node->setAttribute("box-anchor", "fill");
  mapsWidget->isFocusable = true;
  mapsContent->addWidget(mapsWidget);

  // put handler on container so crosshair, etc. don't swallow pan
  mapsContent->addHandler([this](SvgGui* gui, SDL_Event* event){
    if(event->type == SDL_FINGERDOWN)
      gui->setPressed(mapsContent);
    return app->touchHandler->sdlEvent(gui, event);
  });

  // recenter, reorient btns
  // we could switch to different orientation modes (travel direction, compass direction) w/ multiple taps
  reorientBtn = new Button(loadSVGFragment(reorientSVG));  //createToolbutton(MapsApp::uiIcon("compass"), "Reorient");
  reorientBtn->setMargins(0, 0, 6, 0);
  reorientBtn->onClicked = [this](){ app->reorient(); };
  reorientBtn->setVisible(false);
  // prevent complete UI layout when compass icon is rotated
  reorientBtn->selectFirst(".toolbutton-content")->layoutIsolate = true;

  // Recenter (i.e. jump to GPS location) button

  Menu* recenterMenu = createMenu(Menu::VERT);
  enableGPSBtn = createCheckBoxMenuItem("Enable GPS");
  enableGPSBtn->onClicked = [this](){ app->toggleSensors(); };
  enableGPSBtn->setChecked(app->sensorFlags() != 0);
  recenterMenu->addItem(enableGPSBtn);

  followGPSBtn = createCheckBoxMenuItem("Follow");
  followGPSBtn->onClicked = [this](){ app->toggleFollow(); };
  recenterMenu->addItem(followGPSBtn);
#if PLATFORM_DESKTOP
  recenterMenu->addItem("Set Location", [this](){ app->debugSetLocation(); });
#endif
  recenterMenu->addItem("Previous View", [this](){ app->gotoCameraPos(CameraPosition(app->prevCamPos)); });

  //recenterBtn = createToolbutton(MapsApp::uiIcon("gps-location"), "Recenter");
  recenterBtn = new Button(widgetNode("#roundbutton"));
  recenterBtn->setIcon(MapsApp::uiIcon(app->sensorFlags() ? "gps-location" : "gps-location-off"));
  recenterBtn->onClicked = [this](){ app->recenter(); };

  recenterBtn->addWidget(recenterMenu);
  setupLongPressMenu(recenterBtn, recenterMenu);

  // GPS status button (show satellite status when searching for position)

  gpsStatusBtn = new Widget(loadSVGFragment(gpsStatusSVG));
  gpsStatusBtn->setMargins(0, 0, 6, 0);
  gpsStatusBtn->setVisible(false);

  progressWidget = new ProgressCircleWidget;
  progressWidget->setMargins(0, 0, 6, 0);
  progressWidget->setVisible(false);
  // debug "Step tile loading": click shows next tile that is ready
  progressWidget->addHandler([this](SvgGui* gui, SDL_Event* event){
    return event->type == SDL_FINGERDOWN && MapsApp::devHooks && MapsApp::devHooks->releaseTile();
  });

  bool revbtns = MapsApp::cfg()["ui"]["reverse_map_btns"].as<bool>(false);
  Widget* floatToolbar = createColumn({progressWidget, gpsStatusBtn, reorientBtn, recenterBtn});
  floatToolbar->node->setAttribute("box-anchor", revbtns ? "bottom left" : "bottom right");
  floatToolbar->setMargins(10, 10);
  floatToolbar->layoutIsolate = true;
  mapsContent->addWidget(floatToolbar);

  scaleBar = new ScaleBarWidget(app->map.get());
  scaleBar->node->setAttribute("box-anchor", revbtns ? "bottom right" : "bottom left");
  scaleBar->setMargins(6, 10);
  scaleBar->showZoom = IS_DEBUG || MapsApp::cfg()["ui"]["show_debug"].as<bool>(false);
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
  attribBtn->onClicked = [this](){ app->mapsSources->populateSourceEdit(app->mapsSources->currSource); };
  mapsContent->addWidget(attribBtn);

  // misc setup
  placeInfoProviderIdx = 1;  //pluginManager->placeFns.size();
  // set window stylesheet
  themeCb->setChecked(MapsApp::cfg()["ui"]["theme"].as<std::string>("") != "light");
  themeCb->onClicked();
}

// Tangram and app debug menus (debug builds, or release builds w/ ui.show_debug set)
void MapsGui::addDebugMenus(Menu* overflowMenu)
{
#ifdef NDEBUG
  if(MapsApp::cfg()["ui"]["show_debug"].as<bool>(false))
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
      const Location& currLocation = app->currLocation;
      double t = mSecSinceEpoch()/1000.0;
      double lat = currLocation.lat + 0.00005*(0.5 + std::rand()/real(RAND_MAX));
      double lng = currLocation.lng + 0.00005*(0.5 + std::rand()/real(RAND_MAX));
      double alt = currLocation.alt + 0.35*(-0.5 + 2*(std::rand()/real(RAND_MAX)));
      app->updateLocation(Location{t, lat, lng, 10, alt, 10, NAN, 0, NAN, 0});
      app->updateOrientation(t, app->orientation + 5*std::rand()/real(RAND_MAX), 0, 0);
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
      MapsApp::platform->isOffline = offline;
      MapsApp::config["force_offline"] = offline;
    };
    appDebugMenu->addItem(offlineCb);

    // experimental label placement: zoom-in incumbency and no ghost boxes (LabelManager)
    Button* stableLabelsCb = createCheckBoxMenuItem("Stable labels");
    stableLabelsCb->onClicked = [=](){
      stableLabelsCb->setChecked(!stableLabelsCb->isChecked());
      setDebugFlag(Tangram::DebugFlags::stable_labels, stableLabelsCb->isChecked());
      MapsApp::platform->requestRender();
    };
    appDebugMenu->addItem(stableLabelsCb);

    if(MapsApp::devHooks) {
      Button* holdTilesCb = createCheckBoxMenuItem("Step tile loading");
      holdTilesCb->onClicked = [=](){
        holdTilesCb->setChecked(!holdTilesCb->isChecked());
        MapsApp::devHooks->holdTiles(holdTilesCb->isChecked());
      };
      appDebugMenu->addItem(holdTilesCb);
    }
    if(MapsApp::cfg()["force_offline"].as<bool>(false))
      offlineCb->onClicked();

    Timer* fakeLocTimer = NULL;
    Button* fakeLocCb = createCheckBoxMenuItem("Simulate motion");
    fakeLocCb->onClicked = [=]() mutable {
      fakeLocCb->setChecked(!fakeLocCb->isChecked());
      if(fakeLocTimer) {
        MapsApp::gui->removeTimer(fakeLocTimer);
        fakeLocTimer = NULL;
      }
      if(fakeLocCb->isChecked())
        fakeLocTimer = MapsApp::gui->setTimer(2000, win, [&](){ MapsApp::runOnMainThread(fakeLocFn); return 2000; });
    };
    appDebugMenu->addItem(fakeLocCb);

    appDebugMenu->addItem("Dump YAML", [this](){
      std::string filename = MapsApp::baseDir + "dump_scene.yaml";
      std::ofstream fout(filename);
      fout << yamlToStr(app->map->getScene()->config(), 10);
      LOGW("Scene YAML dumped to %s", filename.c_str());
    });
    appDebugMenu->addItem("Print JS stats", [this](){ app->dumpJSStats(); });
    appDebugMenu->addItem("Set location", [this](){ app->debugSetLocation(); });
    overflowMenu->addSubmenu("App debug", appDebugMenu);
  }
}

void MapsGui::showPanelContainer(bool show)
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

void MapsGui::showPanel(Widget* panel, bool isSubPanel)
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

bool MapsGui::popPanel()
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

void MapsGui::maximizePanel(bool maximize)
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
  bool isLight = MapsApp::cfg()["ui"]["theme"].as<std::string>("") == "light";
  // top-inset uses panel header color, which is inverted from theme; light status bar content for dark background
  platformSetStatusBarStyle(maximize ? isLight : app->sceneConfig()["application"]["dark_base_map"].as<bool>(false));

  //Widget* minbtn = panelHistory.back()->selectFirst(".minimize-btn");
  //if(minbtn)
  //  minbtn->setVisible(!maximize);
}

// make this a static method or standalone fn?
Toolbar* MapsGui::createPanelHeader(const SvgNode* icon, const char* title)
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

Button* MapsGui::createPanelButton(const SvgNode* icon, const char* title, Widget* panel, bool menuitem)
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
    if(event->type == MapsGui::PANEL_OPENED)
      btn->setChecked(true);
    else if(event->type == MapsGui::PANEL_CLOSED)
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

Widget* MapsGui::createMapPanel(Toolbar* header, Widget* content, Widget* fixedContent, bool canMinimize)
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

