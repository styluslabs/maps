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

  const makeSrc = function(title, sport) {
    var updates = {}
    updates["styles.raster-strava0-" + sport + ".mix"] = ["raster-common", "raster-colorize", "raster-opacity"]
    addMapSource("strava0-" + sport, { "title": "Strava0 Heatmap" + title, "url": urlStart + sport + urlEnd,
      "max_zoom": 14, "zoom_offset": 1, "headers": headers, "layer": true, "updates": updates });
  }
  makeSrc("", "all");
  makeSrc(" (Run)", "run");
  makeSrc(" (Bike)", "ride");
  //makeSrc(" (Ski)", "winter");
}

if(secrets.strava_session) {
  stravaHeatmapAuth();
  setInterval(stravaHeatmapAuth, Math.round((23 + Math.random()) * 3600 * 1000));
}
