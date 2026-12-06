package com.styluslabs.maps;

import android.content.res.AssetManager;
import android.view.Surface;

public class MapsLib
{
  static {
    // library name set by TARGET in Makefile (Android)
    System.loadLibrary("droidmaps");
  }

  public static native void init(MapsActivity mapsActivity, AssetManager assetManager, String extFileDir, int versionCode);
  public static native void surfaceChanged(int width, int height, int topinset, int botinset);
  public static native void surfaceCreated(Surface surface, float dpi);
  public static native void surfaceDestroyed();
  public static native void onPause();
  public static native void onResume();
  public static native void onTrimMemory(int level);  // level is ComponentCallbacks2.TRIM_MEMORY_*
  public static native void onLowPower(int state);
  public static native void touchEvent(int ptrId, int action, int t, float x, float y, float p);
  public static native void keyEvent(int keycode, int action);
  public static native void charInput(int c, int newCursorPosition);
  public static native void onUrlComplete(long requestHandle, byte[] rawDataBytes, String errorMessage);
  public static native void updateLocation(int provider, long time, double lat, double lng, float poserr, double alt, float alterr, float dir, float direrr, float spd, float spderr);
  public static native void updateOrientation(long time, float azimuth, float pitch, float roll);
  public static native void updateGpsStatus(int satsVisible, int satsUsed);
  public static native void updatePressure(double time, float hPa);  // time in seconds since epoch
  public static native void updateSteps(double time, int nsteps);
  public static native void openFileDesc(int request, String filename, int fd);
  public static native void handleUri(String uri);
  public static native void imeTextUpdate(String text, int selStart, int selEnd);
}
