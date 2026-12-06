// Windows: MapsApp platform hooks and location (Win32 Location API); platform layer is
//  ugui/platforms/winmain.cpp and appMain() is in mapsapp.cpp
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "mapsapp.h"
#include "ugui/svggui_platform.h"
#include "util.h"
#include "log.h"

bool MapsApp::openURL(const char* url) { return platformOpenURL(url); }
void MapsApp::notifyStatusBarBG(bool) {}
void MapsApp::setServiceState(int state, float intervalSec, float minDist) {}
void MapsApp::updateServiceNotification(const char* text, int64_t startMs) {}
void MapsApp::getSafeAreaInsets(float *top, float *bottom) { *top = 0; *bottom = 0; }
void MapsApp::extractAssets(const char*) {}

// Win32 location API
// It seems Win32 Sensor API may not work for GPS on Windows 10+; code removed 22 March 2026
// ublox u-center "Universal Gnss Driver" mode (worked at least once) uses DeviceIoControl to communicate
//  directly with GNSS driver, e.g. sending IOCTL_GNSS_START_FIXSESSION
#include <locationapi.h>
#include <propvarutil.h>
#include <propkey.h>

class LocationEvents : public ILocationEvents
{
  LONG refs = 1;
  ILocation* pLoc = nullptr;
public:
  // IUnknown
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
  ULONG STDMETHODCALLTYPE Release() override {
    LONG n = InterlockedDecrement(&refs);
    if (!n) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (riid == IID_IUnknown || riid == IID_ILocationEvents)
        { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr; return E_NOINTERFACE;
  }

  // Called when a new location report arrives
  HRESULT STDMETHODCALLTYPE OnLocationChanged(REFIID reportType, ILocationReport* pReport) override
  {
    if(reportType != IID_ILatLongReport) { return S_OK; }
    ILatLongReport* pLL = nullptr;
    if(FAILED(pReport->QueryInterface(IID_ILatLongReport, (void**)&pLL))) { return S_OK; }

    SYSTEMTIME st = {};
    pReport->GetTimestamp(&st);
    FILETIME ft = {};
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER uli;
    uli.LowPart  = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    int64_t unixMs = (int64_t)(uli.QuadPart / 10000) - 11644473600000LL;

    double lat = 0, lon = 0, alt = 0, poserr = 0, alterr = 0;
    pLL->GetLatitude(&lat);
    pLL->GetLongitude(&lon);
    pLL->GetAltitude(&alt);       // may fail if unavailable
    pLL->GetErrorRadius(&poserr);
    pLL->GetAltitudeError(&alterr);
    // COM calls this from message dispatch (STA) inside platformProcessEvents(), so queue for app thread
    Location loc{unixMs/1000.0, lat, lon, float(poserr), alt, float(alterr), 0, 0, 0, 0};
    platformRunOnAppThread([loc](){ if(MapsApp::inst) { MapsApp::inst->updateLocation(loc); } });
    pLL->Release();
    return S_OK;
  }

  // Called when the status of a report type changes
  HRESULT STDMETHODCALLTYPE OnStatusChanged(REFIID reportType, LOCATION_REPORT_STATUS status) override {
    switch (status) {
      case REPORT_NOT_SUPPORTED:  LOGW("GPS: Not Supported"); break;
      case REPORT_ERROR:          LOGW("GPS: Error"); break;
      case REPORT_ACCESS_DENIED:  LOGW("GPS: Access Denied"); break;
      case REPORT_INITIALIZING:   LOGD("GPS: Initializing"); break;
      case REPORT_RUNNING:        LOGD("GPS: Running"); break;
    }
    return S_OK;
  }

  void Setup() {
    CoCreateInstance(CLSID_Location, nullptr, CLSCTX_INPROC_SERVER, IID_ILocation, (void**)&pLoc);
    if(!pLoc) { return; }
    IID types[] = { IID_ILatLongReport };
    pLoc->RequestPermissions(nullptr, types, 1, FALSE);
  }

  void Start(int ratemsec=1000) {
    if(pLoc) { pLoc->RegisterForReport(this, IID_ILatLongReport, ratemsec); }
  }

  void Stop() { if(pLoc) { pLoc->UnregisterForReport(IID_ILatLongReport); } }

  void Cleanup() { if(pLoc) { pLoc->Release(); pLoc = NULL; } }
};

static LocationEvents* locEvents = nullptr;

// Location API is set up on first call (app thread, from MapsApp::createGUI())
void MapsApp::setSensorsEnabled(int sensors)
{
  bool enabled = sensors != 0;  // no barometer on Windows
  if(!locEvents && enabled) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    locEvents = new LocationEvents();
    locEvents->Setup();
  }
  if(!locEvents) { return; }
  if(enabled) { locEvents->Start(); }
  else { locEvents->Stop(); }
}
