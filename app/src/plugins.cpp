#include "plugins.h"
#include "mapsapp.h"
#include "mapsgui.h"
#include "mapsearch.h"
#include "mapsources.h"
#include "bookmarks.h"
#include "tracks.h"
#include "util.h"
#include "util/yamlPath.h"
#include "mapwidgets.h"

#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"
#include "usvg/svgpainter.h"


PluginManager* PluginManager::inst = NULL;

// duktape ref: https://duktape.org/api.html

bool PluginManager::dukTryCall(duk_context* ctx, int nargs)
{
  if(duk_pcall(ctx, nargs) == DUK_EXEC_SUCCESS)
    return true;
  if(duk_is_error(ctx, -1)) {
    duk_get_prop_string(ctx, -1, "stack");
    LOGW("JS call error: %s\n", duk_safe_to_string(ctx, -1));
    duk_pop(ctx);
  }
  else
    LOGW("JS other error: %s\n", duk_safe_to_string(ctx, -1));
  return false;
}

PluginManager::PluginManager(MapsApp* _app) : MapsComponent(_app)
{
  inst = this;
  reload();
}

void PluginManager::reload()
{
  cancelRequests(NONE);
  clearTimers();
  searchFns.clear();
  routeFns.clear();
  placeFns.clear();
  commandFns.clear();
  if(jsContext)
    duk_destroy_heap(jsContext);

  jsContext = duk_create_heap_default();  //(NULL, NULL, NULL, NULL, dukErrorHander);
  createFns(jsContext);
  duk_context* ctx = jsContext;

  FSPath sharedDir(app->baseDir, "plugins");
  FSPath localDir(app->baseDir, "plugins_local");
  std::vector<FSPath> files;
  for(auto& f : lsDirectory(sharedDir))
    files.push_back(sharedDir.child(f));
  for(auto& f : lsDirectory(localDir))
    files.push_back(localDir.child(f));
   // load plugins alphabetically
  std::sort(files.begin(), files.end(), [](FSPath& a, FSPath& b){ return a.baseName() < b.baseName(); });
  for(FSPath& file : files) {
    if(file.extension() != "js") continue;
    std::string js = readFile(file.c_str());
    duk_push_string(ctx, file.c_str());
    if(duk_pcompile_lstring_filename(ctx, 0, js.data(), js.size()) != 0)
      LOGW("JS compile error: %s\n%s\n---", duk_safe_to_string(ctx, -1), file.c_str());
    else
      dukTryCall(ctx, 0);  // JS code should call registerFunction()
    duk_pop(ctx);
  }
}

PluginManager::~PluginManager()
{
  inst = NULL;
  clearTimers();
  duk_destroy_heap(jsContext);
}

void PluginManager::cancelRequests(UrlReqType type)
{
  auto it = pendingRequests.begin();
  while(it != pendingRequests.end()) {
    if(type == NONE || it->type == type) {
      // must erase before calling cancelUrlRequest() because request callback could call clearRequest()
      UrlRequestHandle handle = it->handle;
      it = pendingRequests.erase(it);
      MapsApp::platform->cancelUrlRequest(handle);
    }
    else
      ++it;
  }
}

void PluginManager::notifyRequest(UrlRequestHandle handle, int serial)
{
  if(inState != NONE)
    pendingRequests.push_back({inState, handle, serial});
}

PluginManager::UrlReqType PluginManager::clearRequest(int serial)
{
  for(auto it = pendingRequests.begin(); it != pendingRequests.end(); ++it) {
    if(it->serial == serial) {
      UrlReqType type = it->type;
      pendingRequests.erase(it);
      return type;
    }
  }
  return NONE;
}

void PluginManager::jsSearch(int fnIdx, std::string queryStr, LngLat lngLat00, LngLat lngLat11, int flags)
{
  //std::lock_guard<std::mutex> lock(jsMutex);
  auto state = (flags & MapsSearch::LIST_SEARCH) ? LIST_SEARCH : MAP_SEARCH;
  cancelRequests(state);
  inState = state;

  duk_context* ctx = jsContext;
  // fn
  duk_get_global_string(ctx, searchFns[fnIdx].name.c_str());
  // query
  duk_push_string(ctx, queryStr.c_str());
  // bounds - left,bottom,right,top
  auto arr_idx = duk_push_array(ctx);
  duk_push_number(ctx, lngLat00.longitude);
  duk_put_prop_index(ctx, arr_idx, 0);
  duk_push_number(ctx, lngLat00.latitude);
  duk_put_prop_index(ctx, arr_idx, 1);
  duk_push_number(ctx, lngLat11.longitude);
  duk_put_prop_index(ctx, arr_idx, 2);
  duk_push_number(ctx, lngLat11.latitude);
  duk_put_prop_index(ctx, arr_idx, 3);
  // flags
  duk_push_number(ctx, flags);
  // call the fn
  dukTryCall(ctx, 3);
  duk_pop(ctx);
  inState = NONE;
}

static duk_ret_t dukTryJsonDecode(duk_context* ctx, void*)
{
  duk_json_decode(ctx, -1);
  return 1;
}

void PluginManager::jsPlaceInfo(int fnIdx, std::string props, LngLat pos)
{
  cancelRequests(PLACE);
  inState = PLACE;

  duk_context* ctx = jsContext;
  duk_get_global_string(ctx, placeFns[fnIdx].name.c_str());
  duk_push_string(ctx, props.c_str());
  if(!props.empty()) {
    if(duk_safe_call(ctx, &dukTryJsonDecode, NULL, 1, 1) != 0) {
      LOGW("duk_json_decode error on:\n%s", props.c_str());
      duk_pop(ctx);
      duk_push_object(ctx);
    }
  }
  duk_push_number(ctx, pos.longitude);
  duk_push_number(ctx, pos.latitude);
  // call the fn
  dukTryCall(ctx, 3);
  duk_pop(ctx);
  inState = NONE;
}

void PluginManager::jsRoute(int fnIdx, std::string routeMode, const std::vector<LngLat>& waypts)
{
  cancelRequests(ROUTE);
  inState = ROUTE;

  duk_context* ctx = jsContext;
  duk_get_global_string(ctx, routeFns[fnIdx].name.c_str());
  duk_push_string(ctx, routeMode.c_str());
  auto array0 = duk_push_array(ctx);
  for(size_t ii = 0; ii < waypts.size(); ++ii) {
    auto array1 = duk_push_array(ctx);
    duk_push_number(ctx, waypts[ii].longitude);
    duk_put_prop_index(ctx, array1, 0);
    duk_push_number(ctx, waypts[ii].latitude);
    duk_put_prop_index(ctx, array1, 1);
    duk_put_prop_index(ctx, array0, ii);
  }
  dukTryCall(ctx, 2);
  duk_pop(ctx);
  inState = NONE;
}

std::string PluginManager::evalJS(const char* s)
{
  std::string result;
  duk_context* ctx = jsContext;
  if (duk_peval_string(ctx, s) != 0)
    result = fstring("JS eval error: %s", duk_safe_to_string(ctx, -1));
  else
    result = duk_safe_to_string(ctx, -1);
  duk_pop(ctx);
  return result;
}

void PluginManager::onMapEvent(MapEvent_t event)
{
  if(event == SCENE_LOADED)
    onMapEventFn = app->sceneConfig()["application"]["on_map_event"].as<std::string>("");

  //inState = UPDATE; ???
  if(!onMapEventFn.empty()) {
    duk_context* ctx = jsContext;
    duk_get_global_string(ctx, onMapEventFn.c_str());
    duk_push_int(ctx, int(event));
    dukTryCall(ctx, 1);
    duk_pop(ctx);
  }
}

static int registerFunction(duk_context* ctx)
{
  // alternative is to pass fn object instead of name, which we can then add to globals w/ generated name
  const char* name = duk_require_string(ctx, 0);
  StringRef fntype = duk_require_string(ctx, 1);
  const char* title = duk_require_string(ctx, 2);

  if(fntype.startsWith("search"))
    PluginManager::inst->searchFns.push_back({name, fntype.data(), title});
  else if(fntype.startsWith("place"))
    PluginManager::inst->placeFns.push_back({name, fntype.data(), title});
  else if(fntype.startsWith("route"))
    PluginManager::inst->routeFns.push_back({name, fntype.data(), title});
  else if(fntype.startsWith("command"))
    PluginManager::inst->commandFns.push_back({name, fntype.data(), title});
  else
    LOGE("Unsupported plugin function type %s", fntype.data());
  return 0;
}

static void invokeHttpReqCallback(duk_context* ctx, std::string cbvar, const UrlResponse& response)
{
  // get the callback
  //duk_push_global_stash(ctx);
  //duk_get_prop_string(ctx, -2, cbvar.c_str());
  //duk_push_null(ctx);
  //duk_put_prop_string(ctx, -2, cbvar.c_str());  // release for GC
  duk_get_global_string(ctx, cbvar.c_str());
  duk_push_null(ctx);
  duk_put_global_string(ctx, cbvar.c_str());  // release for GC
  // parse response JSON and call callback
  duk_push_lstring(ctx, response.content.data(), response.content.size());
  duk_push_string(ctx, response.error.c_str());
  //char c0 = response.content.size() > 1 ? response.content[0] : '\0';
  // TODO: use DUK_USE_CPP_EXCEPTIONS to catch parsing errors!
  //if(c0 == '[' || c0 == '{')
  //  duk_json_decode(ctx, -1);
  PluginManager::dukTryCall(ctx, 2);
  duk_pop(ctx);
}

static int httpRequest(duk_context* ctx)
{
  static int reqCounter = 0;
  // called from jsSearch, etc., so do not lock jsMutex (alternative is to use recursive_lock)
  duk_idx_t nargs = duk_get_top(ctx);
  auto url = Url(duk_require_string(ctx, 0));
  Tangram::HttpOptions opts;
  opts.headers = nargs > 2 ? duk_require_string(ctx, 1) : "";
  opts.payload = nargs > 3 ? duk_require_string(ctx, 2) : "";
  std::string cbvar = fstring("_httpRequest_%d", ++reqCounter);
  duk_dup(ctx, nargs-1);
  duk_put_global_string(ctx, cbvar.c_str());
  opts.addHeader("User-Agent", MapsApp::platform->defaultUserAgent + " (plugin)");
  // no easy way to get UrlRequestHandle into the callback, so use a separate identifier
  int reqSerial = reqCounter;
  UrlRequestHandle hnd = MapsApp::platform->startUrlRequest(url, opts, [=](UrlResponse&& response) {
    if(!PluginManager::inst) return;  // app shutting down
    if(response.error == Platform::cancel_message)
      return;
    if(!response.error.empty())
      LOGE("Error fetching %s: %s\n", url.string().c_str(), response.error.c_str());
    MapsApp::runOnMainThread([=](){
      // set state for any secondary requests
      PluginManager::inst->inState = PluginManager::inst->clearRequest(reqSerial);
      invokeHttpReqCallback(ctx, cbvar, response);
      PluginManager::inst->inState = PluginManager::NONE;
    });
  });
  PluginManager::inst->notifyRequest(hnd, reqSerial);
  return 0;
}

static int addSearchResult(duk_context* ctx)
{
  // called from startUrlRequest callback so do not lock jsMutex
  // JS: addSearchResult(r.osm_id, r.lat, r.lon, r.importance, flags, tags);
  int64_t osm_id = duk_to_number(ctx, 0);
  double lat = duk_to_number(ctx, 1);
  double lng = duk_to_number(ctx, 2);
  double score = duk_to_number(ctx, 3);
  int flags = duk_to_number(ctx, 4);
  const char* json = duk_json_encode(ctx, 5);    // duktape obj -> string -> rapidjson obj ... not ideal

  auto& ms = MapsApp::inst->mapsSearch;
  if(flags & MapsSearch::UPDATE_RESULTS) {
    ms->resultsUpdated(flags);
  }
  else {
    if(flags & MapsSearch::MAP_SEARCH)
      ms->addMapResult(osm_id, lng, lat, score, json);
    if(flags & MapsSearch::LIST_SEARCH)
      ms->addListResult(osm_id, lng, lat, score, json);
  }
  return 0;
}

static int addMapSource(duk_context* ctx)
{
  const char* keystr = duk_require_string(ctx, 0);
  // accept string or JS object
  const char* yamlstr = duk_is_string(ctx, 1) ? duk_require_string(ctx, 1) : duk_json_encode(ctx, 1);

  auto node = YAML::Load(yamlstr);
  if(node)
    MapsApp::inst->mapsSources->addSource(keystr, YAML::Load(yamlstr));  //, strlen(yamlstr)));
  else
    LOGE("Error parsing map source YAML: %s", yamlstr);
  return 0;
}

static int addBookmark(duk_context* ctx)  //list, 0, props, note, lnglat[0], lnglat[1])
{
  const char* listname = duk_require_string(ctx, 0);
  const char* osm_id = duk_require_string(ctx, 1);
  const char* name = duk_require_string(ctx, 2);
  const char* props = duk_json_encode(ctx, 3);
  const char* notes = duk_require_string(ctx, 4);
  double lng = duk_to_number(ctx, 5);
  double lat = duk_to_number(ctx, 6);
  int date = duk_to_number(ctx, 7);

  auto& mb = MapsApp::inst->mapsBookmarks;
  int list_id = mb->getListId(listname, true);
  mb->addBookmark(list_id, osm_id, name, props, notes, LngLat(lng, lat), date);
  return 0;
}

static int addPlaceInfo(duk_context* ctx)
{
  const char* icon = duk_require_string(ctx, 0);
  const char* title = duk_require_string(ctx, 1);
  const char* value = duk_require_string(ctx, 2);
  MapsApp::inst->ui->addPlaceInfo(icon, title, value);
  return 0;
}

static int addRouteGPX(duk_context* ctx)
{
  const char* gpx = duk_require_string(ctx, 0);
  GpxFile track;
  loadGPX(&track, gpx);
  auto& routes = !track.routes.empty() ? track.routes : track.tracks;
  for(auto& route : routes) {
    // temporary hack until we switch to JSON endpoint for openrouteservice
    auto prevdesc = route.pts.empty() ? "" : route.pts.front().desc;
    for(size_t ii = 1; ii < route.pts.size(); ++ii) {
      if(route.pts[ii].desc == prevdesc)
        route.pts[ii].desc.clear();
      else
        prevdesc = route.pts[ii].desc;
    }
    MapsApp::inst->mapsTracks->addRoute(std::move(route.pts));
  }
  return 0;
}

// eventually we will extend this to accept routes steps and other route info
static int addRoutePolyline(duk_context* ctx)
{
  const char* str = duk_require_string(ctx, 0);
  auto route = decodePolylineStr(str);

  // set elevation if available
  std::vector<float> elev;
  if(duk_is_array(ctx, 1)) {
    duk_size_t len = duk_get_length(ctx, 1);
    elev.reserve(len);
    for(duk_size_t ii = 0; ii < len; ++ii) {
      duk_get_prop_index(ctx, 1, ii);
      if(duk_is_number(ctx, -1))
        elev.push_back(duk_get_number(ctx, -1));
      duk_pop(ctx);
    }
  }
  if(elev.size() > 1) {
    for(size_t ii = 1; ii < route.size(); ++ii) {
      route[ii].dist = route[ii-1].dist + 1000*lngLatDist(route[ii].lngLat(), route[ii-1].lngLat());
    }
    double interval = route.back().dist/(elev.size() - 1);
    LOGD("Calculated elevation interval for valhalla route: %f", interval);
    for(auto& wpt : route) {
      double f0 = wpt.dist/interval;
      size_t idx = std::min(size_t(f0), elev.size()-2);
      double f = f0 - idx;
      wpt.loc.alt = elev[idx]*(1-f) + elev[idx+1]*f;
    }
  }
  // also support array of times?
  if(duk_is_number(ctx, 2) && !route.empty()) {
    route.back().loc.time = duk_get_number(ctx, 2);
  }

  MapsApp::inst->mapsTracks->addRoute(std::move(route));
  return 0;
}

// addRoutePoints(coords, times): coords = [[lng, lat, (elev)], ...] (e.g. GeoJSON LineString coordinates);
//  optional times = array of seconds from start, one per point
static int addRoutePoints(duk_context* ctx)
{
  std::vector<Waypoint> route;
  duk_size_t npts = duk_get_length(ctx, 0);
  bool hasTimes = duk_is_array(ctx, 1) && duk_get_length(ctx, 1) == npts;
  route.reserve(npts);
  for(duk_size_t ii = 0; ii < npts; ++ii) {
    duk_get_prop_index(ctx, 0, ii);
    duk_get_prop_index(ctx, -1, 0);
    duk_get_prop_index(ctx, -2, 1);
    duk_get_prop_index(ctx, -3, 2);
    double lng = duk_to_number(ctx, -3), lat = duk_to_number(ctx, -2);
    double elev = duk_is_number(ctx, -1) ? duk_get_number(ctx, -1) : 0;
    duk_pop_n(ctx, 4);
    double t = 0;
    if(hasTimes) {
      duk_get_prop_index(ctx, 1, ii);
      t = duk_to_number(ctx, -1);
      duk_pop(ctx);
    }
    route.emplace_back(Location{t, lat, lng, 0, elev, 0, 0, 0, 0, 0}, 0.0);
  }
  for(size_t ii = 1; ii < route.size(); ++ii)
    route[ii].dist = route[ii-1].dist + 1000*lngLatDist(route[ii].lngLat(), route[ii-1].lngLat());
  MapsApp::inst->mapsTracks->addRoute(std::move(route));
  return 0;
}

// addRouteStep(instr, idx, turn, street): turn (maneuver keyword, e.g. "slight_left"; see MapsTracks::addRouteStep)
//  and street are optional; if instr is empty, it is generated from turn and street
static int addRouteStep(duk_context* ctx)
{
  const char* instr = duk_require_string(ctx, 0);
  int rteptidx = duk_to_int(ctx, 1);
  const char* turn = duk_is_string(ctx, 2) ? duk_get_string(ctx, 2) : "";
  const char* street = duk_is_string(ctx, 3) ? duk_get_string(ctx, 3) : "";
  MapsApp::inst->mapsTracks->addRouteStep(instr, rteptidx, turn, street);
  return 0;
}

static int notifyError(duk_context* ctx)
{
  std::string type = duk_require_string(ctx, 0);
  const char* msg = duk_require_string(ctx, 1);
  LOGW("Plugin error (%s): %s", type.c_str(), msg);
  if(type == "search")
    MapsApp::inst->mapsSearch->searchPluginError(msg);
  else if(type == "place")
    MapsApp::inst->ui->placeInfoPluginError(msg);
  else if(type == "route")
    MapsApp::inst->mapsTracks->routePluginError(msg);
  return 0;
}

static int readSceneValue(duk_context* ctx)
{
  std::string yamlPath = duk_require_string(ctx, 0);
  const YAML::Node* yamlVal;
  if(yamlPath.substr(0, 7) == "config.")
    yamlVal = Tangram::YamlPath(yamlPath.substr(7)).get(MapsApp::config);
  else
    yamlVal = Tangram::YamlPath(yamlPath).get(MapsApp::inst->sceneConfig());
  // we want blank string for null instead of "~"
  std::string jsonStr = yamlVal && !yamlVal->IsNull() ? yamlToStr(*yamlVal, 0, 0) : "";
  duk_push_string(ctx, jsonStr.c_str());
  if(!jsonStr.empty())
    duk_json_decode(ctx, -1);
  return 1;
}

static int writeSceneValue(duk_context* ctx)
{
  std::string yamlPath = duk_require_string(ctx, 0);
  std::string strVal = duk_safe_to_string(ctx, 1);
  if(yamlPath.substr(0, 7) == "config.") {
    auto yamlVal = YAML::Load(strVal);
    if(!yamlVal) {
      LOGE("Error parsing YAML string: %s", strVal.c_str());  //, e.what());
      return 0;
    }

    YAML::Node* node = Tangram::YamlPath("+" + yamlPath.substr(7)).get(MapsApp::config);
    if(node) { *node = std::move(yamlVal); }
  }
  else
    MapsApp::inst->mapsSources->updateSceneVar(yamlPath, strVal, "", "false");
  return 0;
}

static int updateSceneLight(duk_context* ctx)
{
  std::string lightname = duk_require_string(ctx, 0);
  const char* paramstr = duk_is_string(ctx, 1) ? duk_require_string(ctx, 1) : duk_json_encode(ctx, 1);
  auto yamlVal = YAML::Load(paramstr);
  if(!yamlVal)
    LOGE("Error parsing YAML string: %s", paramstr);
  else
    MapsApp::inst->mapsSources->updateSceneLight(lightname, yamlVal);
  return 0;
}

static int getCameraPosition(duk_context* ctx)
{
  auto cam = MapsApp::inst->map->getCameraPosition();
  duk_idx_t obj = duk_push_object(ctx);
  duk_push_number(ctx, cam.longitude);  duk_put_prop_string(ctx, obj, "longitude");
  duk_push_number(ctx, cam.latitude);  duk_put_prop_string(ctx, obj, "latitude");
  duk_push_number(ctx, cam.zoom);  duk_put_prop_string(ctx, obj, "zoom");
  duk_push_number(ctx, cam.rotation);  duk_put_prop_string(ctx, obj, "rotation");
  duk_push_number(ctx, cam.tilt);  duk_put_prop_string(ctx, obj, "tilt");
  return 1;
}

static int lookAt(duk_context* ctx)
{
  double lng0 = duk_to_number(ctx, 0);
  double lat0 = duk_to_number(ctx, 1);
  double lng1 = duk_to_number(ctx, 2);
  double lat1 = duk_to_number(ctx, 3);
  double zoom = duk_to_number(ctx, 4);
  MapsApp::inst->lookAt(LngLat(lng0, lat0), LngLat(lng1, lat1), zoom);
  return 0;
}

// timers - callbacks are stored in global stash under "_intervals" keyed by id

void PluginManager::clearTimers()
{
  // gui is deleted (and timers removed by closeWindow) in ~MapsApp before PluginManager is destroyed
  if(MapsApp::gui) {
    for(auto& t : jsTimers) {
      if(t.first != runningTimerId)  // timer callback will return 0 to remove itself
        MapsApp::gui->removeTimer(t.second);
    }
  }
  jsTimers.clear();
  if(jsContext) {
    duk_push_global_stash(jsContext);
    duk_del_prop_string(jsContext, -1, "_intervals");
    duk_pop(jsContext);
  }
}

static int setInterval(duk_context* ctx)
{
  static int timerCounter = 0;
  duk_require_function(ctx, 0);
  int msec = std::max(1, duk_require_int(ctx, 1));
  int id = ++timerCounter;
  // stash[_intervals][id] = fn
  duk_push_global_stash(ctx);
  if(!duk_get_prop_string(ctx, -1, "_intervals")) {
    duk_pop(ctx);
    duk_push_object(ctx);
    duk_dup(ctx, -1);
    duk_put_prop_string(ctx, -3, "_intervals");
  }
  duk_dup(ctx, 0);
  duk_put_prop_index(ctx, -2, id);
  duk_pop_2(ctx);

  auto* pm = PluginManager::inst;
  pm->jsTimers[id] = MapsApp::gui->setTimer(msec, MapsApp::inst->win.get(), [ctx, id, msec](){
    auto* pm = PluginManager::inst;
    if(!pm || !pm->jsTimers.count(id)) return 0;
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "_intervals");
    if(duk_get_prop_index(ctx, -1, id)) {
      pm->runningTimerId = id;
      PluginManager::dukTryCall(ctx, 0);
      pm->runningTimerId = 0;
    }
    duk_pop_3(ctx);
    // clearInterval (or plugin reload) may have been called from callback
    return PluginManager::inst == pm && pm->jsTimers.count(id) ? msec : 0;
  });
  duk_push_int(ctx, id);
  return 1;
}

static int clearInterval(duk_context* ctx)
{
  int id = duk_to_int(ctx, 0);
  auto* pm = PluginManager::inst;
  auto it = pm->jsTimers.find(id);
  if(it == pm->jsTimers.end()) return 0;
  // can't remove timer from inside its own callback; callback will return 0 instead
  if(id != pm->runningTimerId)
    MapsApp::gui->removeTimer(it->second);
  pm->jsTimers.erase(it);
  duk_push_global_stash(ctx);
  if(duk_get_prop_string(ctx, -1, "_intervals"))
    duk_del_prop_index(ctx, -1, id);
  duk_pop_2(ctx);
  return 0;
}

static int consoleLog(duk_context* ctx)
{
  const char* msg = duk_require_string(ctx, 0);
  logMsg("PLUGIN LOG: %s\n", msg);
  return 0;
}

void PluginManager::createFns(duk_context* ctx)
{
  // create C functions
  duk_push_c_function(ctx, registerFunction, 3);
  duk_put_global_string(ctx, "registerFunction");
  duk_push_c_function(ctx, notifyError, 2);
  duk_put_global_string(ctx, "notifyError");
  duk_push_c_function(ctx, httpRequest, DUK_VARARGS);
  duk_put_global_string(ctx, "httpRequest");
  duk_push_c_function(ctx, addSearchResult, 6);
  duk_put_global_string(ctx, "addSearchResult");
  duk_push_c_function(ctx, addMapSource, 2);
  duk_put_global_string(ctx, "addMapSource");
  duk_push_c_function(ctx, addBookmark, 8);
  duk_put_global_string(ctx, "addBookmark");
  duk_push_c_function(ctx, addPlaceInfo, 3);
  duk_put_global_string(ctx, "addPlaceInfo");
  duk_push_c_function(ctx, addRouteGPX, 1);
  duk_put_global_string(ctx, "addRouteGPX");
  duk_push_c_function(ctx, addRoutePolyline, 3);
  duk_put_global_string(ctx, "addRoutePolyline");
  duk_push_c_function(ctx, addRoutePoints, 2);
  duk_put_global_string(ctx, "addRoutePoints");
  duk_push_c_function(ctx, addRouteStep, 4);
  duk_put_global_string(ctx, "addRouteStep");
  duk_push_c_function(ctx, readSceneValue, 1);
  duk_put_global_string(ctx, "readSceneValue");
  duk_push_c_function(ctx, writeSceneValue, 2);
  duk_put_global_string(ctx, "writeSceneValue");
  duk_push_c_function(ctx, updateSceneLight, 2);
  duk_put_global_string(ctx, "updateSceneLight");
  duk_push_c_function(ctx, getCameraPosition, 0);
  duk_put_global_string(ctx, "getCameraPosition");
  duk_push_c_function(ctx, lookAt, 5);
  duk_put_global_string(ctx, "lookAt");
  duk_push_c_function(ctx, setInterval, 2);
  duk_put_global_string(ctx, "setInterval");
  duk_push_c_function(ctx, clearInterval, 1);
  duk_put_global_string(ctx, "clearInterval");
  // console.log
  duk_idx_t consoleObj = duk_push_object(ctx);
  duk_push_c_function(ctx, consoleLog, 1);
  duk_put_prop_string(ctx, consoleObj, "log");
  duk_put_global_string(ctx, "console");
  // empty secrets object for pugins don't have to check for existence
  duk_push_object(ctx);
  duk_put_global_string(ctx, "secrets");
}

// for now, we need somewhere to put TextEdit for entering JS commands; probably would be opened from
//  overflow menu, assuming we even keep it

Button* PluginManager::createPanel()
{
  TextEdit* jsEdit = createTitledTextEdit("Command");
  Button* runBtn = createPushbutton("Run");
  SvgText* resultTextNode = createTextNode("");
  TextBox* resultText = new TextBox(resultTextNode);

  std::string aboutSVG = std::string("<text class='weak' box-anchor='left' font-size='12' margin='8 0'>Ascend Maps build ")
  + MapsApp::versionStr + (IS_DEBUG ? " DEBUG" : "") + "\ngithub.com/styluslabs/maps | support@styluslabs.com<text>";

  TextBox* creditsText = new TextBox(loadSVGFragment(aboutSVG.c_str()));
  creditsText->setMargins(6, 6);
  Widget* creditsHRule = createHRule(1);
  creditsHRule->setMargins(4, 0);

  runBtn->onClicked = [=](){
    resultText->setText( evalJS(jsEdit->text().c_str()).c_str() );
    resultText->setText( SvgPainter::breakText(resultTextNode, ui->getPanelWidth() - 20).c_str() );
  };

  Widget* pluginContent = createColumn({jsEdit, runBtn, resultText, creditsHRule, creditsText}, "", "", "fill");

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More");
  Menu* overflowMenu = createMenu(Menu::VERT_LEFT, false);
  overflowBtn->setMenu(overflowMenu);
  overflowMenu->addItem("Reload plugins", [=](){ reload(); });
  // Android: default baseDir (Android/data/...) cannot be browsed by other apps
#if PLATFORM_IOS
  // baseDir is Documents folder, shown in Files app (UIFileSharingEnabled); shareddocuments:// opens Files app
  overflowMenu->addItem("Open config folder", [=](){
    platformOpenURL(("shareddocuments://" + MapsApp::baseDir).c_str());
  });
#elif PLATFORM_DESKTOP
  overflowMenu->addItem("Open config folder", [=](){ platformOpenURL(MapsApp::baseDir.c_str()); });
#endif
  auto toolbar = ui->createPanelHeader(MapsApp::uiIcon("textbox"), "Plugins");
  toolbar->addWidget(createStretch());
  toolbar->addWidget(overflowBtn);
  Widget* pluginPanel = ui->createMapPanel(toolbar, pluginContent, NULL, false);

  Button* pluginBtn = ui->createPanelButton(MapsApp::uiIcon("textbox"), "Plugin console", pluginPanel, true);
  return pluginBtn;
}
