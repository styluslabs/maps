//#define TANGRAM_TRACING
//#include "log.h"
//std::chrono::time_point<std::chrono::system_clock> tangram_log_time_start, tangram_log_time_last;
//std::mutex tangram_log_time_mutex;

#include "mapsearch.h"
#include "mapsapp.h"
#include "mapsgui.h"
#include "bookmarks.h"
#include "plugins.h"
#include "util.h"
#include "mapwidgets.h"
#include "offlinemaps.h"
#include "mapsources.h"

#include "data/tileData.h"
#include "data/formats/mvt.h"
#include "scene/scene.h"
#include "scene/sceneLoader.h"
#include "scene/styleContext.h"

#include "usvg/svgpainter.h"
#include "ugui/svggui.h"
#include "ugui/widgets.h"
#include "ugui/textedit.h"

// building search DB from tiles
SQLiteDB MapsSearch::searchDB;
static sqlite3_stmt* insertStmt = NULL;
static bool hasSearchData = false;

class DummyStyleContext : public Tangram::StyleContext {
public:
  DummyStyleContext() {}  // bypass JSContext creation
};
static DummyStyleContext dummyStyleContext;

static void processTileData(DataTask* task, sqlite3_stmt* stmt, const std::vector<SearchData>& searchData)
{
  using namespace Tangram;
  auto tileData = task->source() ? task->source()->parse(*task) : Mvt::parseTile(*task, 0);
  if(!tileData) return;
  for(const Layer& layer : tileData->layers) {
    for(const SearchData& searchdata : searchData) {
      if(searchdata.layer == layer.name) {
        for(const Feature& feature : layer.features) {
          if(feature.points.empty() || !searchdata.filter.eval(feature, dummyStyleContext))
            continue;
          std::string featname = feature.props.getString("name");
          auto pt = feature.points.front();
          if(pt.x < 0 || pt.y < 0 || pt.x > 1 || pt.y > 1) {
            LOGD("Rejecting POI outside tile: %s", featname.c_str());
            continue;
          }
          auto lnglat = tileCoordToLngLat(task->tileId(), pt);
          std::string tags;
          for(const std::string& field : searchdata.fields) {
            const std::string& s = feature.props.getString(field);
            if(!s.empty())
              tags.append(s).append(" ");
          }
          // insert row
          sqlite3_bind_text(stmt, 1, featname.c_str(), -1, SQLITE_STATIC);
          sqlite3_bind_text(stmt, 2, tags.c_str(), tags.size() - 1, SQLITE_STATIC);  // drop trailing separator
          sqlite3_bind_text(stmt, 3, feature.props.toJson().c_str(), -1, SQLITE_TRANSIENT);
          sqlite3_bind_double(stmt, 4, lnglat.longitude);
          sqlite3_bind_double(stmt, 5, lnglat.latitude);
          if(sqlite3_step(stmt) != SQLITE_DONE)
            LOGE("sqlite3_step failed: %s\n", sqlite3_errmsg(sqlite3_db_handle(stmt)));
          //sqlite3_clear_bindings(stmt);  -- retain binding for tile_id set by caller
          sqlite3_reset(stmt);  // necessary to reuse statement
        }
      }
    }
  }
}

void MapsSearch::indexTileData(DataTask* task, int mapId, const std::vector<SearchData>& searchData)
{
  auto tileId = task->tileId();
  int64_t packedId = packTileId(tileId), cnt = -1;
  if(!searchDB.stmt("SELECT 1 FROM offline_tiles WHERE tile_id = ? LIMIT 1;").bind(packedId).onerow(cnt)) {
    LOGTInit(">>> indexing tile %s", tileId.toString().c_str());
    sqlite3_bind_int64(insertStmt, 6, packedId);  //rowId);  // bind tile_id
    searchDB.exec("BEGIN TRANSACTION");
    processTileData(task, insertStmt, searchData);
    searchDB.exec("COMMIT TRANSACTION");
    LOGT("<<< indexing tile %s", tileId.toString().c_str());
    LOGD("Search indexing completed for tile %s", tileId.toString().c_str());
  }
  searchDB.stmt("INSERT INTO offline_tiles (tile_id, offline_id) VALUES (?,?);").bind(packedId, mapId).exec();
  hasSearchData = true;
}

void MapsSearch::importPOIs(std::string srcuri, int offlineId)
{
  static const char* poiImportSQL = R"#(ATTACH DATABASE '%s' AS poidb;
    BEGIN;
    INSERT INTO main.pois SELECT * FROM poidb.pois;
    INSERT INTO main.offline_tiles SELECT tile_id, %d FROM poidb.pois GROUP BY tile_id;
    COMMIT;
  )#";

  if(searchDB.exec(fstring(poiImportSQL, srcuri.c_str(), offlineId)))
    LOG("POI import from %s completed", srcuri.c_str());
  else
    LOGE("SQL error importing POIs from %s: %s", srcuri.c_str(), searchDB.errMsg());
  // make sure DB is detached even if import fails
  if(!searchDB.exec("DETACH DATABASE poidb;"))
    LOGE("SQL error detaching poidb from search DB: %s", searchDB.errMsg());
}

void MapsSearch::onDelOfflineMap(int mapId)
{
  //DELETE FROM tiles WHERE id IN (SELECT tile_id FROM offline_tiles WHERE offline_id = ? AND
  //  tile_id NOT IN (SELECT tile_id FROM offline_tiles WHERE offline_id <> ?));
  // need to use sqlite3_exec for multiple statments in single string
  searchDB.stmt("DELETE FROM offline_tiles WHERE offline_id = ?;").bind(mapId).exec();
  searchDB.stmt("DELETE FROM pois WHERE tile_id NOT IN (SELECT tile_id FROM offline_tiles);").exec();
  //searchDB.stmt("DELETE FROM tiles WHERE id NOT IN (SELECT tile_id FROM offline_tiles);").exec();
}

std::vector<SearchData> MapsSearch::parseSearchFields(const YAML::Node& node)
{
  std::vector<SearchData> searchData;
  for(const auto& elem : node) {
    Tangram::SceneFunctions dummyFns;
    std::vector<std::string> fields;
    for(const auto& field : elem["fields"])
      fields.push_back(field.Scalar());
    auto filter = Tangram::SceneLoader::generateFilter(dummyFns, elem["filter"]);
    if(dummyFns.empty())
      searchData.push_back({elem["layer"].Scalar(), std::move(fields), std::move(filter)});
    else
      LOGE("search_data entry ignored - filters do not support JS functions");
  }
  return searchData;
}

static const char* POI_SCHEMA = R"SQL(BEGIN;
--CREATE TABLE tiles(id INTEGER PRIMARY KEY, z INTEGER, x INTEGER, y INTEGER, timestamp INTEGER DEFAULT (CAST(strftime('%s') AS INTEGER)));
--CREATE UNIQUE INDEX tiles_tile_id ON tiles (z, x, y);
CREATE TABLE offline_tiles(tile_id INTEGER, offline_id INTEGER);
CREATE UNIQUE INDEX offline_index ON offline_tiles (tile_id, offline_id);
CREATE TABLE pois(name TEXT, tags TEXT, props TEXT, lng REAL, lat REAL, tile_id INTEGER);
CREATE VIRTUAL TABLE pois_fts USING fts5(name, tags, content='pois');
CREATE INDEX pois_tile_id ON pois (tile_id);

-- trigger to delete pois when tile row deleted
--CREATE TRIGGER tiles_delete AFTER DELETE ON tiles BEGIN
--  DELETE FROM pois WHERE tile_id = OLD.rowid;
--END;

-- triggers to keep the FTS index up to date.
CREATE TRIGGER pois_insert AFTER INSERT ON pois BEGIN
  INSERT INTO pois_fts(rowid, name, tags) VALUES (NEW.rowid, NEW.name, NEW.tags);
END;
CREATE TRIGGER pois_delete AFTER DELETE ON pois BEGIN
  INSERT INTO pois_fts(pois_fts, rowid, name, tags) VALUES ('delete', OLD.rowid, OLD.name, OLD.tags);
END;
CREATE TRIGGER pois_update AFTER UPDATE ON pois BEGIN
  INSERT INTO pois_fts(pois_fts, rowid, name, tags) VALUES ('delete', OLD.rowid, OLD.name, OLD.tags);
  INSERT INTO pois_fts(rowid, name, tags) VALUES (NEW.rowid, NEW.name, NEW.tags);
END;
COMMIT;)SQL";

bool MapsSearch::initSearch()
{
  // SQLITE_OPEN_URI: importPOIs() ATTACHes file: URI
  FSPath dbPath(MapsApp::baseDir, "fts1.sqlite");
  if(sqlite3_open_v2(dbPath.c_str(), &searchDB.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_URI, NULL) != SQLITE_OK) {
    sqlite3_close(searchDB.release());

    // DB doesn't exist - create it
    if(sqlite3_open_v2(dbPath.c_str(), &searchDB.db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, NULL) != SQLITE_OK) {
      LOGE("Error creating %s", dbPath.c_str());
      sqlite3_close(searchDB.release());
      return false;
    }

    searchDB.exec(POI_SCHEMA);
    // search history - NOCASE causes comparisions to be case-insensitive but still stores case
    //searchDB.exec("CREATE TABLE history(query TEXT UNIQUE COLLATE NOCASE, timestamp INTEGER DEFAULT (CAST(strftime('%s') AS INTEGER)));");
  }
  else if(searchDB.exec("SELECT 1 FROM history LIMIT 1")) {
    // migration
    auto getQuery = searchDB.stmt("SELECT query, timestamp FROM history ORDER BY timestamp;");
    auto putQuery = app->placesDB.stmt("INSERT INTO history (type,key,title,timestamp) VALUES (?,?,?,?);");
    bool ok = true;
    if(getQuery.exec([&](const char* q, int64_t ts){ ok = putQuery.bind(0, q, q, ts).exec() && ok; }) && ok) {
      searchDB.exec("DROP TABLE history;");
    }
  }
  //"PRAGMA synchronous=OFF; PRAGMA count_changes=OFF; PRAGMA journal_mode=MEMORY; PRAGMA temp_store=MEMORY"

  char const* stmtStr = "INSERT INTO pois (name,tags,props,lng,lat,tile_id) VALUES (?,?,?,?,?,?);";
  if(sqlite3_prepare_v2(searchDB.db, stmtStr, -1, &insertStmt, NULL) != SQLITE_OK) {
    LOGE("sqlite3_prepare_v2 error: %s\n", searchDB.errMsg());
    return false;
  }

  if(sqlite3_create_function(searchDB.db, "osmSearchRank", 3, SQLITE_UTF8, 0, udf_osmSearchRank, 0, 0) != SQLITE_OK)
    LOGE("sqlite3_create_function: error creating osmSearchRank for search DB");

  //searchDB.stmt("SELECT COUNT(1) FROM pois;").onerow(npois);  -- counting rows is slow!
  searchDB.stmt("SELECT rowid FROM pois LIMIT 1;").exec([](int64_t){ hasSearchData = true; });

  return true;
}

MapsSearch::MapsSearch(MapsApp* _app) : MapsComponent(_app) { initSearch(); }

MapsSearch::~MapsSearch() {}

void MapsSearch::clearSearchResults()
{
  app->pluginManager->cancelRequests(PluginManager::MAP_SEARCH);  // cancel any outstanding search requests
  app->pluginManager->cancelRequests(PluginManager::LIST_SEARCH);
  app->gui->deleteContents(resultsContent, ".listitem");
  listResultOffset = 0;
  resultCountText->setText(" ");  // use non-empty string to maintain layout height
  mapResults.clear();
  listResults.clear();
  moreMapResultsAvail = false;
  moreListResultsAvail = false;
  markers->reset();
  flyingToResults = false;  // just in case event got dropped
  saveToBkmksBtn->setEnabled(false);
  currSearchPhase = NO_SEARCH;
  retryBtn->setVisible(false);
  retryBtn->setIcon(MapsApp::uiIcon("refresh"));  // error cleared
}

void MapsSearch::clearSearch()
{
  clearSearchResults();
  queryText->setText("");
  searchStr.clear();
  cancelBtn->setVisible(false);
  if(app->searchActive) {
    //app->map->updateGlobals({SceneUpdate{"global.search_active", "false"}});
    app->map->getScene()->hideExtraLabels = false;
    app->mapsBookmarks->restoreBookmarks();
  }
  app->searchActive = false;
}

// addMapResult() and addListResult() are now only used by online search (plugins)
void MapsSearch::addMapResult(int64_t id, double lng, double lat, float rank, const char* json)
{
  // for online searches, we don't want to clear previous results until we get new results
  if(newMapSearch) {
    mapResults.clear();
    markers->reset();
    newMapSearch = false;
  }
  mapResults.push_back({id, {lng, lat}, rank, json});
}

void MapsSearch::addListResult(int64_t id, double lng, double lat, float rank, const char* json)
{
  listResults.push_back({id, {lng, lat}, rank, json});
}

void MapsSearch::searchPluginError(const char* err)
{
  retryBtn->setIcon(MapsApp::uiIcon("retry"));
  retryBtn->setVisible(true);
  resultCountText->setText("Search failed");
}

void MapsSearch::offlineMapSearch(std::string queryStr, LngLat lnglat00, LngLat lngLat11)
{
  int64_t gen = ++mapSearchGen;
  searchWorker.enqueue([=](){
    if(gen < mapSearchGen) { return; }
    std::vector<SearchResult> res;
    res.reserve(MAX_MAP_RESULTS);
    bool abort = false;
    const char* query = "SELECT pois.rowid, lng, lat, rank, props FROM pois_fts JOIN pois "
        "ON pois.ROWID = pois_fts.ROWID WHERE pois_fts MATCH ? AND pois.lng >= ? AND pois.lat >= ? AND "
        "pois.lng <= ? AND pois.lat <= ? ORDER BY rank LIMIT 1000;";
    searchDB.stmt(query)
        .bind(queryStr, lnglat00.longitude, lnglat00.latitude, lngLat11.longitude, lngLat11.latitude)
        .exec([&](int rowid, double lng, double lat, double score, const char* json){
          res.push_back({rowid, {lng, lat}, float(score), json});
          if(gen < mapSearchGen) { abort = true; }
        }, false, &abort);

    if(gen < mapSearchGen) {
      LOGD("Map search aborted - generation %d < %d", gen, mapSearchGen.load());
      return;
    }
    MapsApp::runOnMainThread([this, res=std::move(res)]() mutable {
      mapResults = std::move(res);
      markers->reset();
      resultsUpdated(MAP_SEARCH | (mapResults.size() >= MAX_MAP_RESULTS ? MORE_RESULTS : 0));
    });
  });
}

void MapsSearch::offlineListSearch(std::string queryStr, LngLat, LngLat, int flags)
{
  // if results don't fill height, scroll area won't scroll, so onScroll won't be called to get more results!
  int limit = std::max(20, int(app->win->winBounds().height()/42 + 1));
  int offset = listResults.size();
  int64_t gen = ++listSearchGen;

  searchWorker.enqueue([=](){
    if(gen < listSearchGen) { return; }
    std::vector<SearchResult> res;
    res.reserve(limit);
    bool abort = false;
    // should we add tokenize = porter to CREATE TABLE? seems we want it on query, not content!
    // if '*' not appended to string, we assume categorical search - no info for ranking besides dist
    std::string query = fstring("SELECT pois.rowid, lng, lat, rank, props FROM pois_fts JOIN pois ON"
        " pois.ROWID = pois_fts.ROWID WHERE pois_fts MATCH ? ORDER BY osmSearchRank(%s, lng, lat) LIMIT %d OFFSET ?;",
        (queryStr.back() != '*' || sortByDist) ? "-1.0" : "rank", limit);
    searchDB.stmt(query)
        .bind(queryStr, offset)
        .exec([&](int rowid, double lng, double lat, double score, const char* json){
          res.push_back({rowid, {lng, lat}, float(score), json});
          if(gen < listSearchGen) { abort = true; }
        }, false, &abort);

    if(gen < listSearchGen) {
      LOGD("List search aborted - generation %d < %d", gen, listSearchGen.load());
      return;
    }
    MapsApp::runOnMainThread([this, flags, limit, res=std::move(res)]() mutable {
      int f = int(res.size()) >= limit ? (flags | MORE_RESULTS) : flags;  // g++11 bug with mutable nested lambda
      if(listResults.empty())
        listResults = std::move(res);
      else {
        listResults.insert(listResults.end(),
            std::make_move_iterator(res.begin()), std::make_move_iterator(res.end()));
      }
      resultsUpdated(LIST_SEARCH | f);
    });
  });
}

void MapsSearch::onMapEvent(MapEvent_t event)
{
  if(!app->searchActive) { return; }
  if(event == MARKER_PICKED) {
    if(app->pickedMarkerId > 0) {
      if(markers->onPicked(app->pickedMarkerId))
        app->pickedMarkerId = 0;
    }
    return;
  }
  if(event != MAP_CHANGE) { return; }

  Map* map = app->map.get();
  LngLat lngLat00, lngLat11;
  app->getMapBounds(lngLat00, lngLat11);
  if(flyingToResults && !app->mapState.isAnimating()) {  //event == CAMERA_EASE_DONE
    flyingToResults = false;
    if(providerFlags.unified) {  // need to perform map search in new location if not unified!
      updateMapResultBounds(lngLat00, lngLat11); // update bounds for new camera position
      return;
    }
  }
  float zoom = map->getZoom();
  // make sure extra labels still hidden if scene reloaded or source changed
  map->getScene()->hideExtraLabels = zoom < app->cfg()["search"]["min_poi_zoom"].as<float>(19);

  // no search on map move in editing phase
  if(currSearchPhase < RETURN) { return; }
  bool zoomedin = zoom - prevZoom > 0.5f;
  bool zoomedout = zoom - prevZoom < -0.5f;
  bool mapmoved = lngLat00.longitude < dotBounds00.longitude || lngLat00.latitude < dotBounds00.latitude
      || lngLat11.longitude > dotBounds11.longitude || lngLat11.latitude > dotBounds11.latitude;
  // don't search until animation stops
  if(app->mapState.isAnimating()) {}
  else if(!providerFlags.slow && (mapmoved || (moreMapResultsAvail && zoomedin))) {
    updateMapResults(lngLat00, lngLat11, MAP_SEARCH);
    prevZoom = zoom;
  }
  else if(!mapResults.empty() && (zoomedin || zoomedout))
    prevZoom = zoom;
  // any map pan or zoom can potentially affect ranking of list results
  if(mapmoved || zoomedin || zoomedout)
    retryBtn->setVisible(true);
}

void MapsSearch::updateMapResultBounds(LngLat lngLat00, LngLat lngLat11)
{
  double lng01 = fabs(lngLat11.longitude - lngLat00.longitude);
  double lat01 = fabs(lngLat11.latitude - lngLat00.latitude);
  dotBounds00 = LngLat(lngLat00.longitude - lng01/4, lngLat00.latitude - lat01/4);
  dotBounds11 = LngLat(lngLat11.longitude + lng01/4, lngLat11.latitude + lat01/4);
}

void MapsSearch::updateMapResults(LngLat lngLat00, LngLat lngLat11, int flags)
{
  updateMapResultBounds(lngLat00, lngLat11);
  // should we do clearJsSearch() to prevent duplicate results?
  if(providerIdx > 0) {
    newMapSearch = true;
    if(providerFlags.unified && listResults.empty()) { flags |= LIST_SEARCH; }
    app->pluginManager->jsSearch(providerIdx - 1, searchStr, dotBounds00, dotBounds11, flags);
  }
  else
    offlineMapSearch(searchStr, dotBounds00, dotBounds11);
}

void MapsSearch::resultsUpdated(int flags)
{
  if(flags & MAP_SEARCH) {
    newMapSearch = false;  // be sure this is clear in case there were no results
    moreMapResultsAvail = flags & MORE_RESULTS;
    for(size_t idx = 0; idx < mapResults.size(); ++idx) {
      auto& mapres = mapResults[idx];
      auto onPicked = [this, idx](){
        SearchResult& res = mapResults[idx];
        app->setPickResult(res.pos, "", res.tags);
      };
      markers->createMarker(mapres.pos, onPicked, jsonToProps(mapres.tags));
    }
    if(!mapResults.empty())
      saveToBkmksBtn->setEnabled(true);
  }

  if(flags & LIST_SEARCH) {
    moreListResultsAvail = flags & MORE_RESULTS;
    populateResults(flags);
    int nresults = std::max(mapResults.size(), listResults.size());
    bool more = mapResults.size() > listResults.size() ? moreMapResultsAvail : moreListResultsAvail;
    resultCountText->setText(nresults == 1 ? "1 result" :
        fstring("%s%d results", more ? "over " : "" , nresults).c_str());
  }

  // zoom out if necessary to show results if both map and list results complete
  bool fly = mapResults.empty() || ((flags & MAP_SEARCH) && (flags & LIST_SEARCH));
  if((flags & FLY_TO) && !newMapSearch && !listResults.empty() && fly) {
    bool zoomtophits = app->cfg()["search"]["zoom_top_hits"].as<bool>(false);
    Map* map = app->map.get();
    LngLat minLngLat(180, 90), maxLngLat(-180, -90);
    for(size_t ii = 0; ii < listResults.size(); ++ii) {
      auto& res = listResults[ii];
      // if any results are on screen, don't change view
      if(!zoomtophits && map->lngLatToScreenPosition(res.pos.longitude, res.pos.latitude)) { return; }
      if(ii < 5 || lngLatDist(app->getMapCenter(), res.pos) < 2.0) {
        minLngLat.longitude = std::min(minLngLat.longitude, res.pos.longitude);
        minLngLat.latitude = std::min(minLngLat.latitude, res.pos.latitude);
        maxLngLat.longitude = std::max(maxLngLat.longitude, res.pos.longitude);
        maxLngLat.latitude = std::max(maxLngLat.latitude, res.pos.latitude);
      }
    }

    if(minLngLat.longitude != 180) {
      if(!map->lngLatToScreenPosition(minLngLat.longitude, minLngLat.latitude)
          || !map->lngLatToScreenPosition(maxLngLat.longitude, maxLngLat.latitude)) {

        auto campos = map->getEnclosingCameraPosition(minLngLat, maxLngLat);
        campos.rotation = map->getRotation();
        campos.tilt = map->getTilt();
        if(campos.zoom < 10) {
          campos.setLngLat(listResults[0].pos);
          campos.zoom = 10;
        }
        else
          campos.zoom = std::min(16.f, campos.zoom - 0.25f);
        app->gotoCameraPos(campos);

        //app->lookAt(minLngLat, maxLngLat, 16, map->getRotation(), map->getTilt());
        flyingToResults = true;  // has to be set after flyTo()
      }
    }
  }
}

// called externally, e.g., for geo: URIs
void MapsSearch::doSearch(std::string query)
{
  if(query.substr(0, 4) == "geo:") {
    Url uri(query);
    query = uri.path();  // use lat,lng if no query string
    if(uri.hasQuery()) {
      auto qparams = splitStr<std::vector>(uri.query(), "&");
      for(auto& qparam : qparams) {
        if(qparam.substr(0,2) == "q=") {
          query = Url::unEscapeReservedCharacters(qparam.substr(2));
          break;
        }
      }
    }
  }
  ui->showPanel(searchPanel);
  queryText->setText(query.c_str());
  searchText(query, RETURN);
}

void MapsSearch::searchText(std::string query, SearchPhase phase)
{
  Map* map = app->map.get();
  clearSearchResults();
  currSearchPhase = phase;
  query = trimStr(query);
  // transformQuery plugin fn can, e.g., add synonyms to query (e.g., add "fast food" to "restaurant" query)
  if(providerIdx == 0 && !query.empty()) {
    // jsCallFn will return empty string in case of error
    std::string tfquery = phase != EDITING ? app->pluginManager->jsCallFn("transformQuery", query) : "";
    if(!tfquery.empty())
      searchStr = tfquery;
    else {
      // words containing any special characters need to be quoted, so just quote every word (and make AND
      //  operation explicit)
      auto words = splitStr<std::vector>(query, " ", true);
      searchStr = "\"" + joinStr(words, "\" AND \"") + "\"*";
    }
    //LOGD("Search string: %s", searchStr.c_str());
  }
  else
    searchStr = query;
  //map->markerSetVisible(app->pickResultMarker, false);  -- should be handled by MapsApp::clearPickResult()
  //ui->showPanel(searchPanel);
  cancelBtn->setVisible(!searchStr.empty());

  LngLat lngLat00, lngLat11;
  app->getMapBounds(lngLat00, lngLat11);
  // use map center for origin if current location is offscreen
  LngLat loc = app->currLocation.lngLat();
  isCurrLocDistOrigin = map->lngLatToScreenPosition(loc.longitude, loc.latitude);
  searchRankOrigin = isCurrLocDistOrigin ? loc : app->getMapCenter();

  if(phase == EDITING) {
    populateAutocomplete(query);
    if(query.size() > 1 && providerIdx == 0) {  // 2 chars for latin, 1-2 for non-latin (e.g. Chinese)
      offlineListSearch("name : " + searchStr, lngLat00, lngLat11);  // restrict live search to name
    }
    else if(query.size() > 2 && providerIdx > 0 && providerFlags.autocomplete) {
      int flags = LIST_SEARCH | AUTOCOMPLETE | (sortByDist ? SORT_BY_DIST : 0);
      app->pluginManager->jsSearch(providerIdx - 1, searchStr, lngLat00, lngLat11, flags);
    }
    return;
  }

  if(phase == RETURN && query.size() > 1) {
    // don't touch pinned queries
    if(app->historyMaxAge != 0) {
      app->placesDB.stmt("INSERT INTO history (type,key,title) VALUES (?,?,?) ON CONFLICT(type,key) DO UPDATE"
          " SET timestamp = (CAST(strftime('%s') AS INTEGER)) WHERE timestamp < 2147483647;").bind(0, query, query).exec();
    }
    // handle lat,lng string
    if(isDigit(query[0]) || query[0] == '-') {
      LngLat pos = parseLngLat(query.c_str());
      if(!std::isnan(pos.latitude) && !std::isnan(pos.longitude)) {
        // if we close search, no way to edit lat,lng from history
        //if(ui->panelHistory.size() == 1)
        //  ui->popPanel();  // just close search
        app->setPickResult(pos, "", "");
        return;
      }
    }
  }

  //if(searchStr.empty()) { return; }  ... NO! This breaks no-query plugins!!!
  // we want to run map search before list search
  // set FLY_TO for map search because we now only fly when both map and list queries complete
  int flags = (phase == RETURN ? FLY_TO : 0) | (sortByDist ? SORT_BY_DIST : 0);
  if(providerIdx == 0 || !providerFlags.unified)
    updateMapResults(lngLat00, lngLat11, flags | MAP_SEARCH);

  resultCountText->setText("Searching...");
  if(providerIdx == 0)
    offlineListSearch(searchStr, lngLat00, lngLat11, flags | LIST_SEARCH);
  else {
    if(providerFlags.unified)
      updateMapResults(lngLat00, lngLat11, flags | LIST_SEARCH | MAP_SEARCH);
    else
      app->pluginManager->jsSearch(providerIdx - 1, searchStr, lngLat00, lngLat11, flags | LIST_SEARCH);
  }

  app->gui->setFocused(resultsContent);
  ui->maximizePanel(false);
  if(!app->searchActive) {
    //map->updateGlobals({SceneUpdate{"global.search_active", "true"}});
    map->getScene()->hideExtraLabels = map->getZoom() < app->cfg()["search"]["min_poi_zoom"].as<float>(19);
    if(app->cfg()["search"]["hide_bookmarks"].as<bool>(false))
      app->mapsBookmarks->hideBookmarks();  // also hide tracks?
    app->searchActive = true;
  }
}

void MapsSearch::populateAutocomplete(const std::string& query)  //const std::vector<std::string>& history)
{
  if(!query.empty()) {
    app->placesDB.stmt("SELECT rowid,title,timestamp FROM history WHERE type = 0 AND key LIKE ? ORDER BY timestamp DESC LIMIT ?;")
        .bind(query + "%", query.size() > 1 ? 5 : 25) // LIMIT 5 to leave room for results
        .exec([&](int64_t rowid, const char* q, int64_t ts){ listResults.push_back({rowid, {0, 0}, float(ts), q}); });
  }
  else {
    int offset = listResults.size();
    const char* q = "SELECT rowid, type, title, props, lng, lat, timestamp FROM history ORDER BY timestamp DESC LIMIT 25 OFFSET ?;";
    app->placesDB.stmt(q).bind(offset).exec(
      [&](int64_t rowid, int type, std::string title, std::string propstr, double lng, double lat, int64_t ts){
        if(type == 0) { listResults.push_back({rowid, {0, 0}, float(ts), title}); }
        else { listResults.push_back({rowid, {lng, lat}, float(ts), propstr}); }
      });
    moreListResultsAvail = listResults.size() - offset >= 25;
  }
  populateResults(PLACE_HISTORY);
}

void MapsSearch::populateResults(int flags)
{
  static const char* distProtoSVG = R"#(
    <g margin="0 0" layout="flex" flex-direction="row">
      <use class="icon gps-location" display="none" width="16" height="16" xlink:href=":/ui-icons.svg#gps-location" />
      <use class="icon crosshair" display="none" width="16" height="16" xlink:href=":/ui-icons.svg#crosshair" />
      <text class="weak" font-size="12" margin="0 8 0 6"></text>
    </g>
  )#";
  static std::unique_ptr<SvgNode> distProto;
  if(!distProto)
    distProto.reset(loadSVGFragment(distProtoSVG));

  for(size_t ii = listResultOffset; ii < listResults.size(); ++ii) {  //for(const auto& res : results)
    const SearchResult& res = listResults[ii];
    bool queryhist = (flags & PLACE_HISTORY) && res.pos.latitude == 0 && res.pos.longitude == 0;
    std::string namestr = queryhist ? res.tags : app->getPlaceTitle(jsonToProps(res.tags.c_str()));
    std::string placetype = !res.tags.empty() && !queryhist ? app->pluginManager->jsCallFn("getPlaceType", res.tags) : "";
    if(namestr.empty()) { namestr.swap(placetype); }  // we can show type instead of name if present
    if(namestr.empty()) { continue; }  // skip if nothing to show in list
    Button* item = createListItem(MapsApp::uiIcon(queryhist ? "clock" : "search"), namestr.c_str(), placetype.c_str());
    Widget* container = item->selectFirst(".child-container");
    if(queryhist) {
      item->onClicked = [this, namestr](){
        queryText->setText(namestr.c_str());
        searchText(namestr, RETURN);
      };
      Button* pinHistBtn = createToolbutton(MapsApp::uiIcon("thumbtack"), "Pin");
      pinHistBtn->setChecked(res.rank > INT_MAX);
      pinHistBtn->onClicked = [this, rowid=res.id, ts=res.rank](){
        int64_t dt = ts > INT_MAX ? -INT_MAX : INT_MAX;
        app->placesDB.stmt("UPDATE history SET timestamp = timestamp + ? WHERE rowid = ?;").bind(dt, rowid).exec();
        searchText(queryText->text(), EDITING);  // refresh (this will effectively toggle checked state)
      };
      container->addWidget(pinHistBtn);
    }
    else {
      item->onClicked = [this, ii](){
        app->setPickResult(listResults[ii].pos, "", listResults[ii].tags);
      };
      // show distance to search origin
      Widget* distWidget = new Widget(distProto->clone());
      distWidget->selectFirst(isCurrLocDistOrigin ? ".gps-location" : ".crosshair")->setVisible(true);
      double distkm = lngLatDist(searchRankOrigin, res.pos);
      distWidget->setText(MapsApp::distKmToStr(distkm, 1, 3).c_str());  // 3 sig digits so no decimal over 100km
      container->addWidget(distWidget);
    }
    if(flags & PLACE_HISTORY) {
      Button* discardBtn = createToolbutton(MapsApp::uiIcon("discard"), "Remove");
      discardBtn->onClicked = [this, rowid=res.id](){
        app->placesDB.stmt("DELETE FROM history WHERE rowid = ?;").bind(rowid).exec();
        searchText(queryText->text(), EDITING);  // refresh
      };
      container->addWidget(discardBtn);
    }
    item->node->setAttribute("__querytext", namestr.c_str());
    resultsContent->addWidget(item);
  }
  listResultOffset = listResults.size();
}

Button* MapsSearch::createPanel()
{
  static const char* searchHeaderSVG = R"#(
    <g box-anchor="hfill" layout="flex" flex-direction="column">
      <g class="searchbox inputbox toolbar" box-anchor="hfill" layout="box" margin="2 2 0 2">
        <rect class="toolbar-bg background" box-anchor="vfill" width="250" height="20"/>
        <rect class="inputbox-bg" box-anchor="fill" width="150" height="36"/>
        <g class="searchbox_content child-container" box-anchor="hfill" layout="flex" flex-direction="row">
          <g class="toolbutton search-btn" layout="box">
            <rect class="background" box-anchor="hfill" width="36" height="34"/>
            <use margin="0 2" class="icon" width="30" height="30" xlink:href=":/ui-icons.svg#search-menu"/>
          </g>
          <g class="textbox_wrapper" box-anchor="hfill" layout="box">
            <g class="textbox searchbox_text" box-anchor="fill" layout="box">
              <rect class="min-width-rect" fill="none" width="150" height="36"/>
            </g>
            <rect class="noquery-overlay" display='none' fill='none' box-anchor='fill' width='20' height='20'/>
          </g>
          <g class="toolbutton retry-btn" display="none" layout="box">
            <rect class="background" box-anchor="hfill" width="36" height="34"/>
            <use class="icon" width="30" height="30" xlink:href=":/ui-icons.svg#retry"/>
          </g>
          <g class="toolbutton cancel-btn" display="none" layout="box">
            <rect class="background" box-anchor="hfill" width="36" height="34"/>
            <use class="icon" width="26" height="26" xlink:href=":/ui-icons.svg#circle-x"/>
          </g>
        </g>
      </g>
      <g box-anchor="hfill" layout="flex" flex-direction="column">
        <text class="result-count-text" box-anchor="right" margin="0 5" font-size="12"></text>
        <rect class="separator" width="20" height="2" box-anchor="hfill"/>
      </g>
    </g>
  )#";

  SvgG* searchHeaderNode = static_cast<SvgG*>(loadSVGFragment(searchHeaderSVG));
  SvgG* searchBoxNode = static_cast<SvgG*>(searchHeaderNode->selectFirst(".searchbox"));
  SvgG* textEditNode = static_cast<SvgG*>(searchBoxNode->selectFirst(".textbox"));
  SvgNode* overlayNode = searchBoxNode->selectFirst(".noquery-overlay");
  Widget* searchHeader = new Widget(searchHeaderNode);
  textEditNode->addChild(textEditInnerNode());
  queryText = new TextEdit(textEditNode);
  setMinWidth(queryText, 100);

  Button* searchPluginBtn = new Button(searchBoxNode->selectFirst(".search-btn"));
  searchPluginBtn->isFocusable = true;

  Widget* searchBox = new Widget(searchBoxNode);
  setupFocusable(searchBox);  //queryText->isFocusable = false; searchBox->isFocusable = true;
  searchBox->addHandler([this](SvgGui* gui, SDL_Event* event){
    if(SvgGui::isFocusedWidgetEvent(event))
      return queryText->sdlEvent(gui, event);
    return false;
  });

  resultCountText = new TextBox(searchHeaderNode->selectFirst(".result-count-text"));
  resultCountText->setText(" ");  // prevent layout from collapsing

  SvgText* msgnode = createTextNode("No offline search data. Tap here to download or select a different search plugin.");
  Button* noDataMsg = new Button(msgnode);
  noDataMsg->onClicked = [this](){
    // ensure zoom is sufficient for downloaded map to include z14 tiles
    auto campos = app->map->getCameraPosition();
    if(campos.zoom < 9) { campos.zoom = 9; app->map->setCameraPosition(campos); }  // no easing
    app->mapsSources->rebuildSource(MapsApp::cfg()["search"]["offline_source"].as<std::string>("stylus-osm"));
    ui->showPanel(app->mapsOffline->offlinePanel);
    app->mapsOffline->populateOffline();
    //MapsApp::openURL(MapsApp::cfg()["search"]["download_url"].as<std::string>("").c_str());
  };
  searchHeader->addWidget(noDataMsg);
  msgnode->setText(SvgPainter::breakText(msgnode, 250).c_str());  //ui->getPanelWidth() - 70
  noDataMsg->setVisible(false);

  Button* textEditOverlay = new Button(overlayNode);
  textEditOverlay->onClicked = [=](){ searchText("", RETURN); };

  queryText->onChanged = [this](const char* s){
    selectedResultIdx = -1;  // no need to clear checked item since all contents will be deleted
    searchText(s, EDITING);
  };
  queryText->addHandler([this](SvgGui* gui, SDL_Event* event){
    if(event->type == SDL_KEYDOWN) {
      if(event->key.keysym.sym == SDLK_RETURN) {
        auto& resultNodes = resultsContent->containerNode()->children();
        if(selectedResultIdx >= 0 && selectedResultIdx < int(resultNodes.size())) {
          auto it = resultNodes.begin();
          std::advance(it, selectedResultIdx);
          static_cast<Button*>((*it)->ext())->onClicked();
        }
        else if(!queryText->text().empty())
          searchText(queryText->text(), RETURN);
        return true;
      }
      if(event->key.keysym.sym == SDLK_DOWN || event->key.keysym.sym == SDLK_UP) {
        auto& resultNodes = resultsContent->containerNode()->children();
        int n = resultNodes.size();
        if(selectedResultIdx < 0 || selectedResultIdx >= n)
          selectedResultIdx = event->key.keysym.sym == SDLK_DOWN ? 0 : n - 1;
        else {
          auto it = resultNodes.begin();
          std::advance(it, selectedResultIdx);
          static_cast<Button*>((*it)->ext())->setChecked(false);
          int step = event->key.keysym.sym == SDLK_DOWN ? 1 : n - 1;
          selectedResultIdx = (selectedResultIdx + step)%n;
        }
        auto it = resultNodes.begin();
        std::advance(it, selectedResultIdx);
        static_cast<Button*>((*it)->ext())->setChecked(true);
        queryText->setText((*it)->getStringAttr("__querytext", ""));
        sendKeyPress(gui, queryText, SDLK_END);  // move cursor to end of text
        return true;
      }
    }
    else if(event->type == SvgGui::FOCUS_GAINED) {
      ui->maximizePanel(true);
      retryBtn->setVisible(false);  // we could consider keeping visible
    }
    return false;
  });

  // this btn clears search text w/o closing panel (use back btn to close panel)
  cancelBtn = new Button(searchBoxNode->selectFirst(".cancel-btn"));
  cancelBtn->isFocusable = true;
  cancelBtn->onClicked = [=](){
    clearSearch();
    app->gui->setFocused(searchBox);  //queryText);  // cancelBtn won't be visible if text input disabled
    searchText("", EDITING);  // show history
  };

  retryBtn = new Button(searchBoxNode->selectFirst(".retry-btn"));
  retryBtn->isFocusable = true;
  retryBtn->onClicked = [this](){
    if(!queryText->text().empty() || !queryText->isEnabled())
      searchText(queryText->text(), REFRESH);
  };

  auto onSetProvider = [=](int idx) {
    providerIdx = idx;
    std::string title = idx > 0 ? app->pluginManager->searchFns[idx-1].title : "Offline Search";
    static_cast<TextLabel*>(searchPanel->selectFirst(".panel-title"))->setText(title.c_str());
    std::string typestr = idx > 0 ? app->pluginManager->searchFns[idx-1].type : "";
    StringRef type(typestr);
    providerFlags.autocomplete = type.contains("-autocomplete");
    providerFlags.slow = type.contains("-slow");
    providerFlags.unified = type.contains("-unified");
    providerFlags.more = type.contains("-more");
    bool noquery = type.contains("-noquery");
    if(noquery)
      queryText->setText("");
    queryText->setEmptyText(noquery ? "Tap to update" : "");
    queryText->setEnabled(!noquery);
    textEditOverlay->setVisible(noquery);  //&& slow?
    noDataMsg->setVisible(idx == 0 && !hasSearchData);
  };

  std::vector<std::string> cproviders = {"Offline Search"};
  for(auto& fn : app->pluginManager->searchFns)
    cproviders.push_back(fn.title.c_str());

  // default to online search (plugin #1)
  providerIdx = std::min(int(cproviders.size())-1, app->cfg()["search"]["plugin"].as<int>(1));
  auto searchTb = ui->createPanelHeader(MapsApp::uiIcon("search"), cproviders[providerIdx].c_str());
  Menu* searchPluginMenu = createMenu(Menu::VERT_LEFT, false);
  for(size_t ii = 0; ii < cproviders.size(); ++ii) {
    std::string title = cproviders[ii];
    searchPluginMenu->addItem(title.c_str(), [=](){
      onSetProvider(ii);
      bool hasquery = queryText->isEnabled();
      if(hasquery)
        app->config["search"]["plugin"] = providerIdx;
      app->gui->setFocused(hasquery ? (Widget*)searchBox : (Widget*)textEditOverlay);
      if(hasquery && queryText->text().empty()) {
        clearSearch();
        searchText("", EDITING);  // show history
      }
      else
        searchText(queryText->text(), RETURN);
    });
  }
  searchPluginBtn->setMenu(searchPluginMenu);

  // result sort order
  static const char* resultSortKeys[] = {"rank", "dist"};
  static const char* sortIcons[] = {"sort", "bullseye"};
  std::string initSort = app->cfg()["search"]["sort"].as<std::string>("rank");
  size_t initSortIdx = 0;
  while(initSortIdx < 2 && initSort != resultSortKeys[initSortIdx]) { ++initSortIdx; }
  sortByDist = (initSortIdx == 1);
  Button* sortBtn = createToolbutton(MapsApp::uiIcon(sortIcons[initSortIdx]), "Sort");
  Menu* sortMenu = createRadioMenu({"Relevence", "Distance"}, [=](size_t ii){
    app->config["search"]["sort"] = resultSortKeys[ii];
    sortBtn->setIcon(MapsApp::uiIcon(sortIcons[ii]));
    sortByDist = (ii == 1);
    if(!queryText->text().empty())
      searchText(queryText->text(), currSearchPhase);
  }, initSortIdx);
  sortBtn->setMenu(sortMenu);
  searchTb->addWidget(sortBtn);

  Button* overflowBtn = createToolbutton(MapsApp::uiIcon("overflow"), "More");
  Menu* overflowMenu = createMenu(Menu::VERT_LEFT, false);
  overflowBtn->setMenu(overflowMenu);
  saveToBkmksBtn = overflowMenu->addItem("Save as bookmarks", [=](){
    std::string plugin = cproviders[providerIdx];
    std::string query = queryText->text();
    app->mapsBookmarks->createFromSearch(query.empty() ? plugin : plugin + ": " + query, mapResults);
    ui->showPanel(app->mapsBookmarks->listsPanel, false);
  });
  auto clearHistoryFn = [this](std::string res){
    if(res != "OK") { return; }
    app->placesDB.exec("DELETE FROM history;");
    searchText(queryText->text(), EDITING);  // refresh
  };
  overflowMenu->addItem("Clear all history", [=](){
    MapsApp::messageBox("Clear all history", "Delete all place and search history? This action cannot be undone.",
        {"OK", "Cancel"}, clearHistoryFn);
  });
  searchTb->addWidget(overflowBtn);

  resultsContent = createColumn();
  searchPanel = ui->createMapPanel(searchTb, resultsContent, searchHeader);

  searchPanel->addHandler([=](SvgGui* gui, SDL_Event* event) {
    if(event->type == MapsGui::PANEL_OPENED) {
      bool wasenabled = queryText->isEnabled();
      onSetProvider(providerIdx);
      if(queryText->isEnabled()) {
        noDataMsg->setVisible(providerIdx == 0 && !hasSearchData);
        app->gui->setFocused(searchBox);
        // visible event fired before PANEL_OPENED, so refresh history here if queryText was disabled
        // - can't move PANEL_OPENED before VISIBLE because focusing search box maximizes panel, but if panel
        //  is maximized before showPanelContainer(), toolbar won't be hidden; showPanelContainer() makes
        //  current panel visible, so it can't be moved either
        if(!wasenabled) { searchText("", EDITING); }
      }
      else if(providerIdx > 0)  // && !queryText->isEnabled())
        searchText("", RETURN);
    }
    else if(event->type == SvgGui::VISIBLE) {
      if(searchStr.empty() && queryText->isEnabled()) { searchText("", EDITING); }  // refresh history
    }
    else if(event->type == MapsGui::PANEL_CLOSED) {
      clearSearch();
      // clear no-query provider
      providerIdx = app->cfg()["search"]["plugin"].as<int>(0);
    }
    else if(event->type == SvgGui::INVISIBLE)
      ui->maximizePanel(false);
    return false;
  });

  auto scrollWidget = static_cast<ScrollWidget*>(resultsContent->parent());
  scrollWidget->onScroll = [=](){
    // get more list results
    if(moreListResultsAvail && scrollWidget->scrollY >= scrollWidget->scrollLimits.bottom) {
      if(searchStr.empty() && queryText->isEnabled()) { populateAutocomplete(""); return; }
      if(providerIdx > 0 && !providerFlags.more) { return; }
      LngLat lngLat00, lngLat11;
      app->getMapBounds(lngLat00, lngLat11);
      resultCountText->setText("Searching...");
      if(providerIdx == 0)
        offlineListSearch(searchStr, lngLat00, lngLat11, NEXTPAGE);
      else {
        // plugin is responsible for managing data needed to get next page of results, since it may not
        //  just be an offset (e.g., could be a session-specific token)
        int flags = LIST_SEARCH | NEXTPAGE | (sortByDist ? SORT_BY_DIST : 0);
        app->pluginManager->jsSearch(providerIdx - 1, searchStr, lngLat00, lngLat11, flags);
      }
    }
  };

  markers.reset(new MarkerGroup(app->map.get(),
      "layers.search-marker.draw.marker", "layers.search-dot.draw.marker"));

  // main toolbar button
  Menu* searchMenu = createMenu(Menu::VERT);
  searchMenu->addHandler([this, searchMenu](SvgGui* gui, SDL_Event* event){
    if(event->type == SvgGui::VISIBLE) {
      gui->deleteContents(searchMenu->selectFirst(".child-container"));
      // TODO: pinned searches - timestamp column = INF?
      int uiWidth = ui->getPanelWidth();
      const char* sql = "SELECT title FROM history WHERE type = 0 ORDER BY timestamp DESC LIMIT 8;";
      app->placesDB.stmt(sql).exec([&](std::string s){
        Button* item = searchMenu->addItem(s.c_str(), MapsApp::uiIcon("clock"), [=](){
          // clear existing search
          while(!ui->panelHistory.empty()) { ui->popPanel(); }
          ui->showPanel(searchPanel);
          queryText->setText(s.c_str());
          searchText(s, RETURN);
        });
        SvgPainter::elideText(static_cast<SvgText*>(item->selectFirst(".title")->node), uiWidth - 100);
      });

      int nplugins = 0;
      for(size_t ii = 0; ii < app->pluginManager->searchFns.size(); ++ii) {
        auto& fn = app->pluginManager->searchFns[ii];
        if(!StringRef(fn.type).contains("-noquery")) { continue; }
        const char* title = fn.title.c_str();
        searchMenu->addItem(title, MapsApp::uiIcon("search"), [=](){
          // clear existing search
          while(!ui->panelHistory.empty()) { ui->popPanel(); }
          providerIdx = ii+1;
          ui->showPanel(searchPanel);
        });
        if(++nplugins > 3) break;
      }
    }
    return false;
  });

  Button* searchBtn = ui->createPanelButton(MapsApp::uiIcon("search"), "Search", searchPanel);
  searchBtn->setMenu(searchMenu);
  return searchBtn;
}
