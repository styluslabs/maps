// Strava heatmap auth with _strava4_session cookie
function stravaHeatmapAuth()
{
  const urlStart = "https://content-a.strava.com/identified/globalheat/";
  const urlEnd = "/grayscale/{z}/{x}/{y}@2x.png?v=20&missing=empty";

  const userAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36";
  const headers = { "User-Agent": userAgent, "Referer": "https://www.strava.com/" };  //, "Cookie": cookies };

  const authUrl = "https://www.strava.com/maps/global-heatmap";
  const authCookies = "_strava4_session=" + secrets.strava_session;
  const authHeaders = "User-Agent: " + userAgent + "\r\nReferer: https://www.strava.com/\r\nCookie: " + authCookies;

  // auth request to set cookies
  httpRequest(authUrl, authHeaders, function(content, error) {
    if(!content) { console.log("Strava Auth error: " + error); }
    //addMapSource("strava-heatmap", yaml);
  });

  // same source keys as nakarte fallback below (so user doesn't end up with both), but separate cache
  const makeSrc = function(key, title, sport) {
    var updates = {}
    updates["styles.raster-" + key + ".mix"] = ["raster-common", "raster-colorize", "raster-opacity"]
    addMapSource(key, { "title": "Strava Heatmap" + title, "url": urlStart + sport + urlEnd, "cache": "strava0-" + sport,
      "max_zoom": 14, "zoom_offset": 1, "headers": headers, "layer": true, "archived": true, "updates": updates });
  }
  makeSrc("strava-all", "", "all");
  makeSrc("strava-run", " (Run)", "run");
  makeSrc("strava-bike", " (Bike)", "ride");
  //makeSrc("strava-ski", " (Ski)", "winter");
}

// w/o Strava session, use nakarte.me proxy (lower resolution, colored "hot" style)
function stravaHeatmapNakarte()
{
  const urlStart = "https://proxy.nakarte.me/https/content-a.strava.com/identified/globalheat/";
  const urlEnd = "/hot/{z}/{x}/{y}.png";
  const headers = { "Referer": "https://nakarte.me/", "User-Agent":
      "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36" };

  const makeSrc = function(key, title, sport) {
    addMapSource(key, { "title": "Strava Heatmap" + title, "url": urlStart + sport + urlEnd, "cache": key,
      "max_zoom": 15, "headers": headers, "layer": true, "archived": true });
  }
  makeSrc("strava-all", "", "all");
  makeSrc("strava-run", " (Run)", "run");
  makeSrc("strava-bike", " (Bike)", "ride");
  // ski heatmap is also available: sport = "winter"
}

// archived: true only applies to newly added sources - existing sources keep their archived state
if(secrets.strava_session) {
  stravaHeatmapAuth();
  setInterval(stravaHeatmapAuth, Math.round((23 + Math.random()) * 3600 * 1000));
}
else {
  stravaHeatmapNakarte();
}
