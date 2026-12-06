package com.styluslabs.maps;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentCallbacks2;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.Manifest;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Build;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import android.location.Location;
import android.location.LocationManager;
import android.location.LocationListener;
import android.app.Notification.Builder;
//import androidx.core.app.NotificationCompat;
//import com.styluslabs.maps.R;


public class MapsService extends Service implements LocationListener
{
  public static final String START_RECORDING = "START";
  public static final String STOP_RECORDING = "STOP";
  public static final String EXTRA_INTERVAL = "EXTRA_INTERVAL";
  public static final String EXTRA_DISTANCE = "EXTRA_DISTANCE";
  public static final String EXTRA_STATE = "EXTRA_STATE";  // MapsActivity.SERVICE_* flags

  public static final int NOTIFICATION_ID = 1;
  public static final String CHANNEL_ID = "MapsService_channel";
  //private boolean isRecording = false;
  private LocationManager locationManager;
  private SensorManager sensorManager;
  private boolean stepSensorRegistered = false;
  private int serviceState = 0;
  // notification content set from native code (possibly before service is started)
  private static MapsService instance = null;
  private static String notifyText = null;
  private static long notifyStartMs = 0;

  @Override
  public void onCreate()
  {
    super.onCreate();
    locationManager = (LocationManager) getSystemService(LOCATION_SERVICE);
  }

  // GPS left on if interval < 10 sec - see Android GnssLocationProvider.java : GPS_POLLING_THRESHOLD_INTERVAL
  private void startLocationUpdates(float minInterval, float minDistance)
  {
    long intervalMsec = (long)(minInterval*1000);
    locationManager.requestLocationUpdates(LocationManager.GPS_PROVIDER, intervalMsec, minDistance, this);
    if(locationManager.getProvider("fused") != null) {
      MapsActivity.requestFusedUpdates(this, locationManager, intervalMsec, minDistance, this);
    //  onLocationChanged(locationManager.getLastKnownLocation("fused"));
    }
    //else
      onLocationChanged(locationManager.getLastKnownLocation(LocationManager.GPS_PROVIDER));
  }

  @Override
  public void onLocationChanged(Location loc)
  {
    if(loc == null) return;  // getLastKnownLocation() can return null
    MapsActivity.updateLocation(loc, true);
  }

  // sensor event time in seconds since epoch; event.timestamp uses elapsedRealtimeNanos() time base; events may
  //  be delivered late (batching)
  public static double eventTime(SensorEvent event)
  {
    return (System.currentTimeMillis() + (event.timestamp - SystemClock.elapsedRealtimeNanos())/1.0E6)/1000.0;
  }

  // barometer (altitude) and step detector (stationary detection) for track recording in background (MapsActivity
  //  reads barometer while in foreground)
  private final SensorEventListener sensorListener = new SensorEventListener() {
    @Override
    public void onSensorChanged(SensorEvent event)
    {
      double time = eventTime(event);
      int type = event.sensor.getType();
      if(type == Sensor.TYPE_PRESSURE)
        MapsLib.updatePressure(time, event.values[0]);
      else if(type == Sensor.TYPE_STEP_DETECTOR)
        MapsLib.updateSteps(time, 1);
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}
  };

  // step detector requires ACTIVITY_RECOGNITION permission on API 29+ (requested by MapsActivity)
  public static boolean canUseStepSensor(android.content.Context ctx)
  {
    return Build.VERSION.SDK_INT < 29 || ctx.checkSelfPermission(Manifest.permission.ACTIVITY_RECOGNITION)
        == PackageManager.PERMISSION_GRANTED;
  }

  private void startSensors(int state)
  {
    stopSensors();
    serviceState = state;
    if(sensorManager == null)
      sensorManager = (SensorManager)getSystemService(SENSOR_SERVICE);
    Sensor pressure = (state & MapsActivity.SERVICE_BARO) != 0 ?
        sensorManager.getDefaultSensor(Sensor.TYPE_PRESSURE) : null;
    // 1 Hz, max report latency 2 s: GPS wakes CPU every second anyway while recording; latency allows sensor hub
    //  to keep samples while CPU sleeps (if it has a FIFO)
    if(pressure != null)
      sensorManager.registerListener(sensorListener, pressure, 1000000, 2000000);
    registerStepSensor();
  }

  private void registerStepSensor()
  {
    if(sensorManager == null || stepSensorRegistered || (serviceState & MapsActivity.SERVICE_STEPS) == 0
        || !canUseStepSensor(this)) return;
    Sensor steps = sensorManager.getDefaultSensor(Sensor.TYPE_STEP_DETECTOR);
    if(steps != null)
      stepSensorRegistered = sensorManager.registerListener(sensorListener, steps,
          SensorManager.SENSOR_DELAY_NORMAL, 2000000);
  }

  private void stopSensors()
  {
    if(sensorManager != null)
      sensorManager.unregisterListener(sensorListener);
    stepSensorRegistered = false;
  }

  // called by MapsActivity when ACTIVITY_RECOGNITION permission is granted
  public static synchronized void onStepPermissionGranted()
  {
    if(instance != null)
      instance.registerStepSensor();
  }

  @Override
  public void onLowMemory() {
    MapsLib.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_COMPLETE);  // equivalent per Android docs
  }

  @Override
  public int onStartCommand(Intent intent, int flags, int startId)
  {
    // null intent if service is restarted after process was killed; we can't record w/o the native app (which
    //  requires the activity), so just stop - recording is restored (paused) when app is next started
    String action = intent != null ? intent.getAction() : null;
    if(START_RECORDING.equals(action)) {
      synchronized(MapsService.class) {
        instance = this;
        prepareNotification();  // this calls startForeground()
      }
      startLocationUpdates(intent.getFloatExtra(EXTRA_INTERVAL, 0), intent.getFloatExtra(EXTRA_DISTANCE, 0));
      startSensors(intent.getIntExtra(EXTRA_STATE, MapsActivity.SERVICE_RECORD));
    }
    else {  // STOP_RECORDING or null intent
      synchronized(MapsService.class) { instance = null; }
      stopSensors();
      stopForeground(true);
      stopSelf();  //stopSelfResult(startId);
    }
    return START_NOT_STICKY;
  }

  private void prepareNotification()
  {
    if(Build.VERSION.SDK_INT >= 26) {
      NotificationChannel serviceChannel = new NotificationChannel(
          CHANNEL_ID, "Location Service Channel", NotificationManager.IMPORTANCE_DEFAULT);
      serviceChannel.setSound(null, null);
      getSystemService(NotificationManager.class).createNotificationChannel(serviceChannel);
    }
    // type required when targeting API 34+ (also requires FOREGROUND_SERVICE_LOCATION permission)
    if(Build.VERSION.SDK_INT >= 29)
      startForeground(NOTIFICATION_ID, buildNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION);
    else
      startForeground(NOTIFICATION_ID, buildNotification());
  }

  // caller must hold MapsService.class lock
  private Notification buildNotification()
  {
    Intent intent = new Intent(this, MapsActivity.class);
    intent.setAction(Intent.ACTION_MAIN);
    intent.addCategory(Intent.CATEGORY_LAUNCHER);
    PendingIntent pendingIntent = PendingIntent.getActivity(this, 0, intent, PendingIntent.FLAG_IMMUTABLE);

    Notification.Builder builder = new Notification.Builder(this, CHANNEL_ID)  //NotificationCompat
        .setContentTitle("Recording track")
        .setContentText(notifyText != null ? notifyText : "Ascend Maps is recording a track")
        .setSmallIcon(R.drawable.ic_notification)  // white on transparent - generated by scripts/notification-icon.py
        .setOngoing(true)  // prevent dismissal (at least until Android 14)
        .setOnlyAlertOnce(true)  // no sound/vibration/heads-up for updates
        .setContentIntent(pendingIntent);
    if(notifyStartMs > 0) {
      // elapsed time shown by system w/o updates from us
      builder.setWhen(notifyStartMs).setShowWhen(true).setUsesChronometer(true);
    }
    return builder.build();
  }

  @Override
  public void onDestroy()
  {
    synchronized(MapsService.class) { if(instance == this) instance = null; }
    stopSensors();
    super.onDestroy();
  }

  // may be called from any thread
  public static synchronized void updateNotification(String text, long startMs)
  {
    notifyText = text;
    notifyStartMs = startMs;
    if(instance != null)
      instance.getSystemService(NotificationManager.class).notify(NOTIFICATION_ID, instance.buildNotification());
  }

  //@Nullable
  @Override
  public IBinder onBind(Intent intent) { return null; }
}
