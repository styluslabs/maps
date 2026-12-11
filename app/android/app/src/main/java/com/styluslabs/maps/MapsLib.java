package com.styluslabs.maps;

import android.content.res.AssetManager;

// app-specific native methods - see app/android/app/src/main/cpp/androidApp.cpp; platform layer native methods
//  are in com.styluslabs.ugui.MainLib
public class MapsLib
{
  static {
    // library name set by TARGET in Makefile (Android); also loaded by MapsActivity (MapsService uses MapsLib)
    System.loadLibrary("droidmaps");
  }

  public static native void init(MapsActivity mapsActivity, AssetManager assetManager, String extFileDir, int versionCode);
  public static native void onTrimMemory(int level);  // level is ComponentCallbacks2.TRIM_MEMORY_*
  public static native void onLowPower(int state);
  // httpStatus: HTTP status code if a response was received, else 0
  public static native void onUrlComplete(long requestHandle, byte[] rawDataBytes, String errorMessage, int httpStatus);
  public static native void updateLocation(int provider, long time, double lat, double lng, float poserr, double alt, float alterr, float dir, float direrr, float spd, float spderr);
  public static native void updateOrientation(long time, float azimuth, float pitch, float roll);
  public static native void updateGpsStatus(int satsVisible, int satsUsed);
  public static native void updatePressure(double time, float hPa);  // time in seconds since epoch
  public static native void updateSteps(double time, int nsteps);
  public static native void openFileDesc(int request, String filename, int fd);
  public static native void handleUri(String uri);
}
