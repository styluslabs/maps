// UI automation (`ascend --automation <path>`, tests): linked only into desktop dev builds (AUTOMATION=1 -
//  default except for release packages; see Makefile).  MapsApp calls this code only through hooks set by the
//  static initializer below, so the app links w/o it.  Commands: ugui's UiDriver (dump, click, type, wait, ...)
//  plus the map commands below; see `help`.  Also test folder setup for --automation (MapsApp::initTestDirFn) and
//  screenshots (MapsApp::screenshotFn, also used for Shift+PrintScreen).

#include "mapsapp.h"
#include "mapsources.h"
#include "util.h"
#include "ugui/svggui_platform.h"
#include "ugui/uidriver.h"
#include "scene/scene.h"
#include "style/style.h"
#include "tile/tile.h"
#include "tile/tileManager.h"
#include "tile/tileCache.h"
#include "data/tileSource.h"
#include "util/mapProjection.h"
#include "view/view.h"
#include "labels/labelManager.h"
#include "labels/obbBuffer.h"
#include "marker/marker.h"
#include "util/elevationManager.h"
#include "util/asyncWorker.h"
#include <thread>
#include <chrono>
#include <memory>
#include <atomic>
#include <map>
#include <unordered_map>
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>  // symlink()
#include <fstream>
#include <mutex>
#include "log.h"
#include "gl.h"  // Tangram::GL::bindFramebuffer
#include <GL/gl.h>  // glReadPixels, etc. for screenshots
#include <GL/glext.h>
#include "stb_image_write.h"  // for screenshots

extern PlatformWindow* platformWin;  // in mapsapp.cpp

// spent more time trying to get xwd, maim, scrot, etc. working than it took to write this
// save frame (or region w/ top left x, y; w <= 0 for whole window) as PNG from back buffer (before swap; used by
//  automation) or front buffer (after swap; not supported by all drivers, e.g. black image w/ Xvfb + llvmpipe)
static bool screenshotPng(const char* path, int x, int y, int w, int h, bool front = false)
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

// resources to link (linuxapp.cpp)
extern const std::vector<const char*> linkedResources;

static bool initTestDir(const std::string& testDir)
{
  std::string dir = testDir;
  if(dir.empty()) {
    const char* tmp = getenv("TMPDIR");
    std::string tmpl = std::string(tmp && tmp[0] ? tmp : "/tmp") + "/ascend-test-XXXXXX";
    if(!mkdtemp(&tmpl[0])) { LOGE("Unable to create test folder %s", tmpl.c_str()); return false; }
    dir = tempTestDir = tmpl;
    std::atexit([](){ removeTree(tempTestDir); });
  }
  else if(!createPath(FSPath(dir, ""))) { LOGE("Unable to create test folder %s", dir.c_str()); return false; }
  FSPath base(MapsApp::baseDir), test(canonicalPath(FSPath(dir, "")));
  for(const char* l : linkedResources) {
    struct stat st;
    if(lstat(test.child(l).c_str(), &st) == 0) { continue; }  // existing test folder
    if(symlink(base.child(l).c_str(), test.child(l).c_str()) != 0) {
      LOGE("Unable to create symlink %s", test.child(l).c_str());
      return false;
    }
  }
  MapsApp::baseDir = FSPath(test.path, "").path;
  PLATFORM_LOG("Test mode: using %s\n", MapsApp::baseDir.c_str());
  return true;
}

// dump contents of tiles (all vector sources) at screen position to JSON files in base folder
static void dumpTileContents(Map* map, float x, float y)
{
  using namespace Tangram;
  static std::mutex logMutex;
  double lng, lat;
  map->screenPositionToLngLat(x, y, &lng, &lat);

  DataTaskCb cb{[](std::shared_ptr<DataTask> task) {
    if(!task->hasData() || !task->source()) return;
    TileID id = task->tileId();
    std::string filename = MapsApp::baseDir + ::fstring("dump_%s_%d_%d_%d.json", task->source()->name().c_str(), id.z, id.x, id.y);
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

using Tangram::SceneUpdate;
typedef UiDriver::CommandResult CmdRes;
typedef std::vector<std::string> Args;

namespace {

struct MapAutomation
{
  std::unique_ptr<UiDriver> driver;
  FILE* replyOut = NULL;
  int framesDrawn = 0;  // frames drawn since start
  std::vector<SceneUpdate> sceneUpdates;  // from scene command; reapplied after source change

  // state for pending commands
  bool pending = false;
  int pendingStartFrame = 0;
  Timestamp pendingUntil = 0;
  int completeFrames = 0;
  int lastCheckedFrame = 0;
  std::shared_ptr<std::atomic<int>> workersIdle;  // set by marker tasks queued on async workers

  // blank area measurement (`blank` command): per tile source, integrated over time since `blank start`
  struct BlankStats { std::string name; double blankSecs = 0, peak = 0, lastBlankT = 0, frac = 0; };
  std::map<int32_t, BlankStats> blankStats;
  bool blankActive = false;
  double blankStartT = 0, blankPrevT = 0, lastLoadingT = 0;
  int blankFrames = 0;
  void updateBlank();
  std::string blankReport();

  void start(const std::string& path);
  void poll(bool frameDrawn);
  void addCommands();
  void applySceneUpdates();
  bool viewComplete();
  std::string dumpMap();
  bool dumpLabels(const std::string& path);
  std::string labelRecordDir;  // `labels record <dir>`: dump labels after every frame drawn
  int labelRecordCount = 0;
  void beginPending(double timeoutSecs);
  void endPending() { pending = false; workersIdle.reset(); }
};

MapAutomation* automation = NULL;

std::string mapStateStr(Tangram::MapState s)
{
  std::string res = fstring("0x%x", s.flags);
  if(s.viewChanging()) res += " view_changing";
  if(s.labelsChanging()) res += " labels_changing";
  if(s.tilesLoading()) res += " tiles_loading";
  if(s.sceneLoading()) res += " scene_loading";
  if(s.isAnimating()) res += " is_animating";
  return res;
}

// blank area measurement: fraction of map view (grid of ground plane samples; sky excluded) not covered by any tile
//  of each active source drawn this frame (incl. proxies)
static std::map<int32_t, double> blankFractions()
{
  auto& map = MapsApp::inst->map;
  std::map<int32_t, double> res;
  auto* scene = map->getScene();
  if(!scene || !scene->tileManager()) return res;
  auto& view = map->getView();
  std::map<int32_t, std::set<Tangram::TileID>> drawn;
  for(auto& src : scene->tileSources()) {
    if(src->isActiveForZoom(view.getZoom()) && src->isVisible()) drawn[src->id()];
  }
  for(auto& tile : scene->tileManager()->getVisibleTiles()) {
    auto it = drawn.find(tile->sourceID());
    if(it == drawn.end()) continue;
    auto id = tile->getID();
    it->second.insert(Tangram::TileID(id.x, id.y, id.z));
  }
  const int NX = 32, NY = 32;
  float w = view.getWidth(), h = view.getHeight();
  glm::dvec2 pos(view.getPosition());
  std::map<int32_t, int> nblank;
  int nsamples = 0;
  for(int jj = 0; jj < NY; ++jj) {
    for(int ii = 0; ii < NX; ++ii) {
      double t = 0;
      glm::dvec2 m = view.screenToGroundPlane((ii + 0.5f)*w/NX, (jj + 0.5f)*h/NY, 0, &t) + pos;
      if(t <= 0) continue;  // above horizon
      ++nsamples;
      Tangram::TileID tid = Tangram::MapProjection::projectedMetersTile(m, 24);
      for(auto& kv : drawn) {
        bool covered = false;
        for(int z = 24; z >= 0 && !covered; --z)
          covered = kv.second.count(Tangram::TileID(tid.x >> (24 - z), tid.y >> (24 - z), z)) > 0;
        if(!covered) ++nblank[kv.first];
      }
    }
  }
  for(auto& kv : drawn) { res[kv.first] = nsamples > 0 ? double(nblank[kv.first])/nsamples : 0; }
  return res;
}

void MapAutomation::updateBlank()
{
  double now = mSecSinceEpoch()/1000.0;
  // blank fraction is piecewise constant between frames
  for(auto& kv : blankStats) { kv.second.blankSecs += kv.second.frac*(now - blankPrevT); }
  blankPrevT = now;
  auto* scene = MapsApp::inst->map->getScene();
  for(auto& kv : blankFractions()) {
    BlankStats& st = blankStats[kv.first];
    if(st.name.empty() && scene) {
      auto src = scene->getTileSource(kv.first);
      st.name = src ? src->name() : std::to_string(kv.first);
    }
    st.frac = kv.second;
    st.peak = std::max(st.peak, kv.second);
    if(kv.second > 0) { st.lastBlankT = now - blankStartT; }
  }
  if(scene && scene->tileManager()->numLoadingTiles() > 0) { lastLoadingT = now - blankStartT; }
  ++blankFrames;
}

std::string MapAutomation::blankReport()
{
  double now = mSecSinceEpoch()/1000.0;
  std::string out = fstring("elapsed %.3f frames %d last_visible_loading %.3f\n", now - blankStartT,
      blankFrames, lastLoadingT);
  for(auto& kv : blankStats) {
    const BlankStats& st = kv.second;
    double secs = st.blankSecs + st.frac*(now - blankPrevT);
    out += fstring("source %s blank_secs %.3f peak %.3f last_blank %.3f current %.3f\n", st.name.c_str(),
        secs, st.peak, st.lastBlankT, st.frac);
  }
  return out;
}

void MapAutomation::beginPending(double timeoutSecs)
{
  pending = true;
  pendingStartFrame = framesDrawn;
  pendingUntil = mSecSinceEpoch() + Timestamp(1000*timeoutSecs);
  completeFrames = 0;
  lastCheckedFrame = framesDrawn;
  workersIdle.reset();
  MapsApp::platform->requestRender();
}

// view is complete when map reports complete, no tile tasks are in flight for two frames in a row, and tasks
//  queued on the terrain offscreen worker and Map's async worker have run (as in bench replay waitComplete)
bool MapAutomation::viewComplete()
{
  MapsApp* app = MapsApp::inst;
  if(framesDrawn == lastCheckedFrame) return false;  // only check after a new frame
  lastCheckedFrame = framesDrawn;
  auto* scene = app->map->getScene();
  bool complete = app->mapState.viewComplete() && scene && !scene->tileManager()->tasksInFlight();
  completeFrames = complete ? completeFrames + 1 : 0;
  if(!complete) { workersIdle.reset(); }
  if(completeFrames < 2) return false;
  if(!workersIdle) {
    // count reaches 0 when all marker tasks have run
    auto& worker = Tangram::ElevationManager::offscreenWorker;
    auto idle = std::make_shared<std::atomic<int>>(worker ? -2 : -1);
    workersIdle = idle;
    if(worker) { worker->enqueue([idle](){ ++*idle; }); }
    app->map->runAsyncTask([idle](){ ++*idle; });
    return false;
  }
  return *workersIdle >= 0;
}

// StyledMesh::numVertices()/numIndices() are recent; detect them so automation builds w/ older tangram (e.g.
//  baseline builds for testing/shots/shots.py)
template<class M> auto meshVertices(const M& m, int) -> decltype(m.numVertices()) { return m.numVertices(); }
template<class M> size_t meshVertices(const M&, long) { return 0; }
template<class M> auto meshIndices(const M& m, int) -> decltype(m.numIndices()) { return m.numIndices(); }
template<class M> size_t meshIndices(const M&, long) { return 0; }

std::string MapAutomation::dumpMap()
{
  MapsApp* app = MapsApp::inst;
  auto pos = app->map->getCameraPosition();
  std::string out = fstring("camera %.7f %.7f %.3f rotation %.2f tilt %.2f\n", pos.longitude, pos.latitude,
      pos.zoom, pos.rotation*180/M_PI, pos.tilt*180/M_PI);
  out += "state " + mapStateStr(app->mapState) + "\n";
  out += fstring("frames %d\n", framesDrawn);
  auto* scene = app->map->getScene();
  if(!scene) return out + "no scene\n";
  auto* tm = scene->tileManager();
  if(!tm) return out + "no tile manager\n";
  const auto& tiles = tm->getVisibleTiles();
  out += fstring("tiles visible %d loading %d tasks_in_flight %d labels %d\n", int(tiles.size()),
      tm->numLoadingTiles(), int(tm->tasksInFlight()), int(scene->labelManager()->numLabels()));
  out += fstring("tile cache %d (%.1f MB)\n", int(tm->getTileCache()->getNumEntries()),
      tm->getTileCache()->getMemoryUsage()/1048576.0);
  struct Stats { size_t meshes = 0, vertices = 0, indices = 0, bytes = 0; };
  std::map<std::string, Stats> styleStats;
  Stats total;
  for(const auto& tile : tiles) {
    for(const auto& style : scene->styles()) {
      const auto& mesh = tile->getMesh(*style);
      if(!mesh) continue;
      Stats& s = styleStats[style->getName()];
      for(Stats* st : {&s, &total}) {
        st->meshes++;
        st->vertices += meshVertices(*mesh, 0);
        st->indices += meshIndices(*mesh, 0);
        st->bytes += mesh->bufferSize();
      }
    }
  }
  out += "style meshes vertices indices bytes (visible tiles)\n";
  for(const auto& ss : styleStats) {
    const Stats& s = ss.second;
    out += fstring("  %s %d %d %d %d\n", ss.first.c_str(), int(s.meshes), int(s.vertices), int(s.indices),
        int(s.bytes));
  }
  out += fstring("  total %d %d %d %d\n", int(total.meshes), int(total.vertices), int(total.indices),
      int(total.bytes));
  return out;
}

static std::string jsonStr(const std::string& s)
{
  std::string res = "\"";
  for(unsigned char c : s) {
    if(c == '"' || c == '\\') { res += '\\'; res += char(c); }
    else if(c < 0x20) { res += fstring("\\u%04x", c); }
    else { res += char(c); }
  }
  return res + "\"";
}

static const char* labelStateStr(Tangram::Label::State s)
{
  using L = Tangram::Label;
  switch(s) {
  case L::none: return "none";
  case L::fading_in: return "fading_in";
  case L::fading_out: return "fading_out";
  case L::visible: return "visible";
  case L::sleep: return "sleep";
  case L::out_of_screen: return "out_of_screen";
  case L::skip_transition: return "skip_transition";
  case L::dead: return "dead";
  default: return "?";
  }
}

// JSON dump of labels from the last full LabelManager update (collidable labels only): camera, then one line
//  per label w/ id, parent (id of label this one is attached to, or -1), text (needs TANGRAM_LABEL_TEXT, else
//  ""; sprite name for icons), style, type, state, priority, screen position (px, y down) and OBB quads, world
//  position (projected meters; tile labels only), tile, repeat group; see testing/labels/README.md
bool MapAutomation::dumpLabels(const std::string& path)
{
  using namespace Tangram;
  MapsApp* app = MapsApp::inst;
  auto* scene = app->map->getScene();
  if(!scene || !scene->labelManager()) return false;
  FILE* f = fopen(path.c_str(), "w");
  if(!f) return false;
  auto& view = app->map->getView();
  auto viewState = view.state();
  auto pos = app->map->getCameraPosition();
  fprintf(f, "{\"camera\": {\"lng\": %.7f, \"lat\": %.7f, \"zoom\": %.4f, \"rotation\": %.3f, \"tilt\": %.3f,"
      " \"width\": %d, \"height\": %d, \"pixel_scale\": %.3f, \"x\": %.3f, \"y\": %.3f,"
      " \"terrain_3d\": %s},\n \"frame\": %d,\n \"labels\": [", pos.longitude, pos.latitude, pos.zoom,
      pos.rotation*180/M_PI, pos.tilt*180/M_PI, int(view.getWidth()), int(view.getHeight()), view.pixelScale(),
      view.getPosition().x, view.getPosition().y, scene->elevationManager() ? "true" : "false", framesDrawn);
  static const char* types[] = {"point", "line", "curved", "debug"};
  ScreenTransform::Buffer transforms;
  std::vector<Label::OBB> obbs;
  const auto& entries = scene->labelManager()->labelEntries();
  std::unordered_map<const Label*, int> ids;  // id: index in entries, to link child labels (text) to parents
  for(int ii = 0; ii < int(entries.size()); ++ii) { ids[entries[ii].label] = ii; }
  const char* sep = "\n";
  for(int id = 0; id < int(entries.size()); ++id) {
    auto& entry = entries[id];
    Label* label = entry.label;
    if(label->type() == Label::Type::debug) { continue; }
    // as in LabelManager::drawDebug(): transform and OBB ranges in entry are only valid during update
    Range transformRange, obbsRange;
    ScreenTransform transform { transforms, transformRange };
    const glm::mat4& mvp = entry.tile ? entry.tile->mvp() : entry.marker->modelViewProjectionMatrix();
    if(!label->updateScreenTransform(mvp, viewState, nullptr, transform)) { continue; }
    OBBBuffer labelObbs { obbs, obbsRange };
    label->obbs(transform, labelObbs);
#ifdef TANGRAM_LABEL_TEXT
    const std::string& text = label->debugTag;
#else
    const std::string text;
#endif
    const auto& opts = label->options();
    glm::vec2 sc = label->screenCenter();
    auto relIt = label->relative() ? ids.find(label->relative()) : ids.end();
    fprintf(f, "%s{\"id\": %d, \"parent\": %d, \"text\": %s, \"style\": %s, \"type\": \"%s\", \"state\": \"%s\", \"occluded\": %s,"
        " \"prio\": %.6g, \"cand\": %.6g, \"x\": %.2f, \"y\": %.2f, \"depth\": %.6g, \"w\": %.1f, \"h\": %.1f,"
        " \"anchor\": %d, \"child\": %s, \"group\": %zu, \"repeat\": %.1f, \"hash\": %zu, \"proxy\": %s",
        sep, id, relIt != ids.end() ? relIt->second : -1, jsonStr(text).c_str(), jsonStr(entry.style->getName()).c_str(), types[int(label->type())],
        labelStateStr(label->state()), label->isOccluded() ? "true" : "false", opts.priority,
        label->candidatePriority(), sc.x, sc.y, label->screenCoord().z, label->dimension().x,
        label->dimension().y, label->anchorIndex(), label->isChild() ? "true" : "false", opts.repeatGroup,
        opts.repeatDistance, label->hash(), entry.proxy ? "true" : "false");
    if(entry.tile) {
      glm::vec3 mc = label->modelCenter();
      glm::dvec2 world = entry.tile->getOrigin() + glm::dvec2(mc.x, mc.y)*entry.tile->getScale();
      auto id = entry.tile->getID();
      fprintf(f, ", \"tile\": \"%d/%d/%d\", \"mx\": %.2f, \"my\": %.2f", id.z, id.x, id.y, world.x, world.y);
    }
    else if(entry.marker) { fprintf(f, ", \"marker\": %u", entry.marker->id()); }
    fprintf(f, ", \"obbs\": [");
    const char* osep = "";
    for(auto& obb : labelObbs) {
      const auto& q = obb.getQuad();
      fprintf(f, "%s[%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f]", osep, q[0].x, q[0].y, q[1].x, q[1].y,
          q[2].x, q[2].y, q[3].x, q[3].y);
      osep = ",";
    }
    fprintf(f, "]}");
    sep = ",\n";
  }
  fprintf(f, "\n]}\n");
  fclose(f);
  return true;
}

void MapAutomation::applySceneUpdates()
{
  MapsApp* app = MapsApp::inst;
  for(const SceneUpdate& upd : sceneUpdates) {
    auto& upds = app->sceneUpdates;
    upds.erase(std::remove_if(upds.begin(), upds.end(),
        [&](const SceneUpdate& u){ return u.path == upd.path; }), upds.end());
    upds.push_back(upd);
  }
  app->loadSceneFile();
}

void MapAutomation::addCommands()
{
  UiDriver* d = driver.get();
  MapsApp* app = MapsApp::inst;

  d->addCommand("view", "view <lng> <lat> <zoom> [rotation] [tilt] - set camera (degrees; no animation)",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() < 4 || args.size() > 6) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    auto pos = app->map->getCameraPosition();
    pos.longitude = atof(args[1].c_str());
    pos.latitude = atof(args[2].c_str());
    pos.zoom = float(atof(args[3].c_str()));
    pos.rotation = args.size() > 4 ? float(atof(args[4].c_str())*M_PI/180) : 0;
    pos.tilt = args.size() > 5 ? float(atof(args[5].c_str())*M_PI/180) : 0;
    app->followState = MapsApp::NO_FOLLOW;
    app->map->setCameraPosition(pos);
    MapsApp::platform->requestRender();
    return UiDriver::CMD_DONE;
  });

  d->addCommand("scene", "scene <path> <value> - scene update (kept across source changes), e.g."
      " scene layers.roads.draw.lines.width 12px", [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 3) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    auto it = std::find_if(sceneUpdates.begin(), sceneUpdates.end(),
        [&](const SceneUpdate& u){ return u.path == args[1]; });
    if(it != sceneUpdates.end()) { it->value = args[2]; }
    else { sceneUpdates.push_back(SceneUpdate{args[1], args[2]}); }
    applySceneUpdates();
    return UiDriver::CMD_DONE;
  });

  d->addCommand("source", "source <name> - switch map source (key in mapsources.yaml)",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 2) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    app->mapsSources->rebuildSource(args[1]);
    if(!sceneUpdates.empty()) { applySceneUpdates(); }
    return UiDriver::CMD_DONE;
  });

  d->addCommand("debug", "debug <flag> on|off - Tangram debug flag: freeze_tiles, proxy_colors, tile_bounds,"
      " labels, tangram_infos, draw_all_labels, tangram_stats, selection_buffer, depth_buffer",
      [=](const Args& args, std::string& status, std::string& out) {
    static const char* flags[] = {"freeze_tiles", "proxy_colors", "tile_bounds", "labels", "tangram_infos",
        "draw_all_labels", "tangram_stats", "selection_buffer", "depth_buffer"};
    if(args.size() != 3 || (args[2] != "on" && args[2] != "off")) {
      status = "error: wrong arguments";
      return UiDriver::CMD_DONE;
    }
    for(int ii = 0; ii < int(sizeof(flags)/sizeof(flags[0])); ++ii) {
      if(args[1] != flags[ii]) { continue; }
      Tangram::setDebugFlag(Tangram::DebugFlags(ii), args[2] == "on");
      // tile bounds are drawn w/ debug styles added at scene load
      if(ii == Tangram::DebugFlags::tile_bounds) { app->loadSceneFile(); }
      MapsApp::platform->requestRender();
      return UiDriver::CMD_DONE;
    }
    status = "error: unknown flag " + args[1];
    return UiDriver::CMD_DONE;
  });

  d->addCommand("blank", "blank start|stop|now - measure map area not covered by drawn tiles (per source):"
      " blank screen-seconds, peak fraction, time of last blank frame since start", [=](const Args& args,
      std::string& status, std::string& out) {
    if(args.size() != 2) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    if(args[1] == "start") {
      blankStats.clear();
      blankFrames = 0;
      lastLoadingT = 0;
      blankStartT = blankPrevT = mSecSinceEpoch()/1000.0;
      blankActive = true;
      updateBlank();  // initial state
      MapsApp::platform->requestRender();
    }
    else if(args[1] == "stop") {
      out = blankReport();
      blankActive = false;
    }
    else if(args[1] == "now") {
      for(auto& kv : blankFractions()) {
        auto src = MapsApp::inst->map->getScene()->getTileSource(kv.first);
        out += fstring("source %s blank %.3f\n", src ? src->name().c_str() : "?", kv.second);
      }
    }
    else { status = "error: wrong arguments"; }
    return UiDriver::CMD_DONE;
  });

  // `wait complete`; other wait commands are passed on to UiDriver
  d->addCommand("wait", "wait complete [secs] - until map view is complete (tiles and labels loaded)"
      " after at least one frame (default timeout 60 s); wait frames <n> - until n more frames are drawn",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() == 3 && args[1] == "frames") {
      if(!pending) { beginPending(60); }
      if(framesDrawn >= pendingStartFrame + atoi(args[2].c_str())) {
        endPending();
        return UiDriver::CMD_DONE;
      }
      MapsApp::platform->requestRender();
      if(mSecSinceEpoch() <= pendingUntil) { return UiDriver::CMD_PENDING; }
      endPending();
      status = "error: timed out";
      return UiDriver::CMD_DONE;
    }
    if(args.size() < 2 || args[1] != "complete") { return UiDriver::CMD_UNHANDLED; }
    if(!pending) { beginPending(args.size() > 2 ? atof(args[2].c_str()) : 60); }
    MapsApp::platform->requestRender();  // app doesn't redraw while idle
    if(framesDrawn > pendingStartFrame && viewComplete()) {
      endPending();
      return UiDriver::CMD_DONE;
    }
    if(mSecSinceEpoch() > pendingUntil) {
      endPending();
      status = "error: timed out";
      out = dumpMap();
      return UiDriver::CMD_DONE;
    }
    return UiDriver::CMD_PENDING;
  });

  d->addCommand("draw", "draw on|off - off: frames update map and UI (tile loading, labels, 3D terrain depth) but"
      " draw nothing, except for screenshots; map selection (picking) needs drawing",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 2 || (args[1] != "on" && args[1] != "off")) {
      status = "error: wrong arguments";
      return UiDriver::CMD_DONE;
    }
    MapsApp::noDraw = args[1] == "off";
    MapsApp::platform->requestRender();
    return UiDriver::CMD_DONE;
  });

  d->addCommand("screenshot", "screenshot <file.png> [x y w h] - save next frame (or region, in pixels from"
      " top left)", [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 2 && args.size() != 6) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    if(!pending) {
      beginPending(10);
      MapsApp::drawNextFrame = true;  // w/ draw off
    }
    if(framesDrawn == pendingStartFrame) {
      MapsApp::platform->requestRender();
      if(mSecSinceEpoch() <= pendingUntil) { return UiDriver::CMD_PENDING; }
      endPending();
      status = "error: timed out waiting for frame";
      return UiDriver::CMD_DONE;
    }
    endPending();
    int x = 0, y = 0, w = 0, h = 0;
    if(args.size() == 6) {
      x = atoi(args[2].c_str()); y = atoi(args[3].c_str()); w = atoi(args[4].c_str()); h = atoi(args[5].c_str());
    }
    if(!screenshotPng(args[1].c_str(), x, y, w, h)) { status = "error: unable to write " + args[1]; }
    return UiDriver::CMD_DONE;
  });

  d->addCommand("dumptile", "dumptile [x y] - dump contents of tiles (all vector sources) at map viewport center or"
      " point (in pixels) to JSON files in base folder (written asynchronously)",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 1 && args.size() != 3) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    Point p = args.size() == 3 ? Point(atof(args[1].c_str()), atof(args[2].c_str()))
        : app->getMapViewport().center();
    dumpTileContents(app->map.get(), p.x, p.y);
    return UiDriver::CMD_DONE;
  });

  d->addCommand("labels", "labels <file.json> - dump labels from last label update (text, state, priority,"
      " screen and world position, OBBs; see testing/labels/README.md); labels record <dir>|stop - dump labels"
      " after every frame drawn to <dir>/NNN.json (max 1000)",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() == 3 && args[1] == "record") {
      labelRecordDir = args[2] == "stop" ? "" : args[2];
      out = fstring("%d frames", labelRecordCount);
      labelRecordCount = 0;
      return UiDriver::CMD_DONE;
    }
    if(args.size() != 2) { status = "error: wrong arguments"; return UiDriver::CMD_DONE; }
    if(!dumpLabels(args[1])) { status = "error: unable to write " + args[1]; }
    return UiDriver::CMD_DONE;
  });

  // `dump map`; other dump commands are passed on to UiDriver
  d->addCommand("dump", "dump map - camera, map state, tile counts, mesh stats per style (visible tiles)",
      [=](const Args& args, std::string& status, std::string& out) {
    if(args.size() != 2 || args[1] != "map") { return UiDriver::CMD_UNHANDLED; }
    out = dumpMap();
    return UiDriver::CMD_DONE;
  });
}

// drive app w/ text commands (see UiDriver::queueCommand) read from path (e.g. a FIFO, reopened after each
//  writer closes it) or stdin if path is "-"; replies are written to path + ".out" (stdout for stdin)
void MapAutomation::start(const std::string& path)
{
  if(path == "-")
    replyOut = stdout;
  else {
    struct stat st;
    if(stat(path.c_str(), &st) != 0 && mkfifo(path.c_str(), 0600) != 0) {
      PLATFORM_LOG("Unable to create FIFO %s\n", path.c_str());
      return;
    }
    replyOut = fopen((path + ".out").c_str(), "w");
    if(!replyOut) {
      PLATFORM_LOG("Unable to open %s.out\n", path.c_str());
      return;
    }
  }
  driver.reset(new UiDriver(MapsApp::gui));
  driver->modalTimeout = 0;  // dialogs stay open until commands close them (`set timeout <secs>` to change)
  FILE* out = replyOut;
  driver->replyFn = [out](const std::string& r){ fputs(r.c_str(), out); fflush(out); };
  driver->onQuit = [](){ MapsApp::runApplication = false; };
  // points for mouse/tap/longpress/drag: geo:<lng>,<lat> -> window coords (map viewport is whole window, in px)
  driver->resolvePoint = [](const std::string& spec, Point* p){
    double lng, lat, x, y;
    char extra;
    if(sscanf(spec.c_str(), "geo:%lf,%lf%c", &lng, &lat, &extra) != 2) { return false; }
    MapsApp::inst->map->lngLatToScreenPosition(lng, lat, &x, &y);
    *p = Point(x, y)/MapsApp::gui->paintScale;
    return true;
  };
  addCommands();
  UiDriver* d = driver.get();
  // reader thread blocks in open/read, so it is detached (process exit ends it)
  std::thread([d, path](){
    for(;;) {
      FILE* in = path == "-" ? stdin : fopen(path.c_str(), "r");  // blocks until a writer opens FIFO
      if(!in) return;
      char buf[4096];
      while(fgets(buf, sizeof(buf), in))
        d->queueCommand(buf);
      if(in == stdin) return;
      fclose(in);
    }
  }).detach();
  // event loop doesn't wake w/o input events, so wake periodically for wait/sleep commands
  std::thread([](){
    for(;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      PLATFORM_WakeEventLoop();
    }
  }).detach();
  PLATFORM_LOG("UI automation: reading commands from %s\n", path == "-" ? "stdin" : path.c_str());
}

void MapAutomation::poll(bool frameDrawn)
{
  if(frameDrawn) {
    ++framesDrawn;
    if(blankActive) { updateBlank(); }
    if(!labelRecordDir.empty() && labelRecordCount < 1000) {
      dumpLabels(fstring("%s/%03d.json", labelRecordDir.c_str(), labelRecordCount++));
    }
  }
  if(driver) { driver->poll(); }
}

}  // namespace

static bool startAutomation(const std::string& path)
{
  if(automation) return false;  // already started
  automation = new MapAutomation;
  automation->start(path);
  if(automation->driver) { return true; }
  delete automation;
  automation = NULL;
  return false;
}

// start automation in a running app (normal mode, not test mode), e.g. from gdb, from any thread and at any
//  stop point: `call (int)ascendStartAutomation("/tmp/a")`, then continue.  Only copies the path and sets a
//  flag (no locks, no allocation), so it can't deadlock w/ other stopped threads; automation starts on the
//  main thread after the next main loop iteration, which needs an event (e.g. move the mouse over the window).
//  Creates the FIFO if needed.  Returns 1 if accepted
static char pendingPath[1024];
static std::atomic<bool> pendingStart{false};

extern "C" int ascendStartAutomation(const char* path)
{
  if(!path || !path[0] || strlen(path) >= sizeof(pendingPath) || pendingStart || automation) { return 0; }
  strcpy(pendingPath, path);
  pendingStart = true;
  return 1;
}

// referenced from the static initializer so the linker keeps ascendStartAutomation (release builds link w/
//  --gc-sections, which removes unreferenced functions; the used attribute doesn't prevent that)
static int (* volatile ascendStartAutomationRef)(const char*) = NULL;

// MapsApp's hook pointers are constant initialized (NULL), so setting them from a static initializer is safe
static struct AutomationInit {
  AutomationInit() {
    ascendStartAutomationRef = ascendStartAutomation;
    MapsApp::startAutomationFn = startAutomation;
    MapsApp::initTestDirFn = initTestDir;
    MapsApp::screenshotFn = screenshotPng;
    MapsApp::automationPoll = [](bool frameDrawn){
      if(pendingStart) {
        startAutomation(pendingPath);
        pendingStart = false;
      }
      if(automation) { automation->poll(frameDrawn); }
    };
  }
} automationInit;
