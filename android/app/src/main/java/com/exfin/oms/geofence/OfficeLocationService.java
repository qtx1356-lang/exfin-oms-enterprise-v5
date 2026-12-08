package com.exfin.oms.geofence;

import android.Manifest;
import android.app.AlarmManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.PendingIntent;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.location.Location;
import android.location.LocationManager;
import android.os.SystemClock;
import android.os.Build;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;

import androidx.annotation.Nullable;
import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

import com.google.android.gms.location.FusedLocationProviderClient;
import com.google.android.gms.location.LocationCallback;
import com.google.android.gms.location.LocationRequest;
import com.google.android.gms.location.LocationResult;
import com.google.android.gms.location.LocationServices;
import com.google.android.gms.location.Priority;

import com.google.firebase.auth.FirebaseAuth;
import com.google.firebase.auth.FirebaseUser;

import org.json.JSONObject;

import java.net.HttpURLConnection;
import java.net.URL;
import java.io.OutputStream;

/**
 * Native foreground location service for automatic office attendance.
 * This service is intentionally independent of the WebView/Activity lifecycle so
 * attendance continues while the app is minimized and while the display is off.
 */
public class OfficeLocationService extends Service {
    public static final String TAG = "OfficeLocationService";
    public static final String CHANNEL_ID = "exfin_oms_location_channel";
    public static final int NOTIFICATION_ID = 2502;

    private static final String KEY_PENDING_EXIT_CANDIDATE_TIMESTAMP = "pending_exit_candidate_timestamp";
    private static final String KEY_PENDING_EXIT_CANDIDATE_SESSION_ID = "pending_exit_candidate_session_id";
    private static final String KEY_PENDING_EXIT_CANDIDATE_DATE = "pending_exit_candidate_date";

    // Indoor GPS multipath can place a phone 30-60m away after only a few
    // metres of movement. Require three confidence-qualified readings spanning
    // at least 12 seconds; hardware geofence callbacks only wake this service.
    private static final int REQUIRED_OUTSIDE_CONFIRMATIONS = 3;
    private static final long MIN_OUTSIDE_CONFIRMATION_WINDOW_MS = 12000L;
    private static final long MAX_OUTSIDE_CONFIRMATION_GAP_MS = 20000L;
    private static final int REQUIRED_INSIDE_CONFIRMATIONS = 2;

    private static boolean isServiceRunning = false;
    private FusedLocationProviderClient fusedLocationClient;
    private LocationCallback locationCallback;
    private PowerManager.WakeLock cpuWakeLock;
    private int consecutiveOutsideCount = 0;
    private int consecutiveInsideCount = 0;
    private long firstOutsideConfirmationTime = 0L;
    private long lastOutsideConfirmationTime = 0L;

    public static boolean isRunning() {
        return isServiceRunning;
    }

    public static void start(Context context) {
        if (context == null) return;
        try {
            Intent intent = new Intent(context, OfficeLocationService.class);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent);
            } else {
                context.startService(intent);
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed to start OfficeLocationService: " + e.getMessage(), e);
        }
    }

    public static void stop(Context context) {
        if (context == null) return;
        try {
            context.stopService(new Intent(context, OfficeLocationService.class));
        } catch (Exception e) {
            Log.e(TAG, "Failed to stop OfficeLocationService: " + e.getMessage(), e);
        }
    }

    public static void verifyCurrentLocationAndDecide(Context context) {
        if (context == null) return;
        if (ContextCompat.checkSelfPermission(context, Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "Cannot verify current location: precise location permission is not granted.");
            return;
        }

        try {
            LocationManager lm = (LocationManager) context.getSystemService(Context.LOCATION_SERVICE);
            boolean locationEnabled = lm != null && (Build.VERSION.SDK_INT < Build.VERSION_CODES.P
                    ? (lm.isProviderEnabled(LocationManager.GPS_PROVIDER) || lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER))
                    : lm.isLocationEnabled());
            if (!locationEnabled) {
                Log.w(TAG, "Cannot verify current location: device Location Services are OFF.");
                return;
            }

            FusedLocationProviderClient client = LocationServices.getFusedLocationProviderClient(context);
            client.getCurrentLocation(Priority.PRIORITY_HIGH_ACCURACY, null)
                    .addOnSuccessListener(loc -> {
                        if (loc == null || !OfficeGeofenceHelper.isLocationTrustworthyForAttendance(loc)) {
                            Log.w(TAG, "Current location verification unavailable or inaccurate.");
                            return;
                        }

                        double distance = OfficeGeofenceHelper.calculateDistance(
                                loc.getLatitude(), loc.getLongitude(),
                                OfficeGeofenceHelper.OFFICE_LAT, OfficeGeofenceHelper.OFFICE_LNG
                        );
                        OfficeGeofenceHelper.saveLastLocationDiagnostic(
                                context, loc.getLatitude(), loc.getLongitude(),
                                loc.getAccuracy(), loc.getTime(), distance
                        );

                        JSONObject activeSession = OfficeGeofenceHelper.getActiveSession(context);
                        String state = activeSession != null ? activeSession.optString("sessionState", "ACTIVE") : "NO_SESSION";

                        if ("NO_SESSION".equalsIgnoreCase(state)) {
                            if (distance <= OfficeGeofenceHelper.AUTHORITATIVE_RADIUS_METERS) {
                                Log.i(TAG, "[LOCATION_RECOVERY] Current location is inside 25m. Starting native monitoring for stable automatic check-in.");
                                start(context);
                            } else {
                                Log.i(TAG, "[LOCATION_RECOVERY] Current location is outside 25m (" + Math.round(distance) + "m). No attendance mutation.");
                            }
                        } else if ("ACTIVE".equalsIgnoreCase(state)) {
                            if (distance > OfficeGeofenceHelper.AUTHORITATIVE_RADIUS_METERS) {
                                // Never turn a single recovery fix into an EXIT. Start the
                                // background service and let its consecutive-reading guard
                                // confirm the transition.
                                Log.i(TAG, "[LOCATION_RECOVERY] Current location is outside 25m (" + Math.round(distance) + "m). Starting native monitoring for stable exit confirmation.");
                                start(context);
                            }
                        } else if ("PENDING_EXIT_CONFIRMATION".equalsIgnoreCase(state)
                                || "PENDING_AUTO_CHECKOUT".equalsIgnoreCase(state)
                                || OfficeGeofenceHelper.STATE_EXIT_PROMPT_RESOLVED_OUTSIDE.equalsIgnoreCase(state)
                                || "RETURNING_TO_OFFICE".equalsIgnoreCase(state)) {
                            if (distance <= OfficeGeofenceHelper.AUTHORITATIVE_RADIUS_METERS) {
                                // Never turn a single recovery fix into a RETURN. The
                                // service will require consecutive inside readings.
                                Log.i(TAG, "[LOCATION_RECOVERY] Current location is back inside 25m. Starting native monitoring for stable return confirmation.");
                                start(context);
                            }
                        }
                    })
                    .addOnFailureListener(e -> Log.w(TAG, "Current location recovery failed: " + e.getMessage()));
        } catch (Exception e) {
            Log.e(TAG, "Error in verifyCurrentLocationAndDecide: " + e.getMessage(), e);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        isServiceRunning = true;
        acquireCpuWakeLock();
        Log.i(TAG, "OfficeLocationService created. Starting foreground monitoring with screen-off protection.");
        createNotificationChannel();
        Notification notification = buildNotification("Active Office Attendance Monitoring");
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed to startForeground: " + e.getMessage(), e);
        }

        fusedLocationClient = LocationServices.getFusedLocationProviderClient(this);
        startLocationUpdates();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        isServiceRunning = true;
        acquireCpuWakeLock();
        Log.i(TAG, "OfficeLocationService onStartCommand executed; START_STICKY background monitoring active.");
        return START_STICKY;
    }

    private void acquireCpuWakeLock() {
        try {
            if (cpuWakeLock != null && cpuWakeLock.isHeld()) return;
            PowerManager powerManager = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (powerManager != null) {
                cpuWakeLock = powerManager.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, TAG + ":AttendanceCpu");
                cpuWakeLock.setReferenceCounted(false);
                cpuWakeLock.acquire();
                Log.i(TAG, "[BACKGROUND_ATTENDANCE] Partial CPU wake lock acquired; screen-off GPS processing remains active.");
            }
        } catch (Exception e) {
            Log.w(TAG, "[BACKGROUND_ATTENDANCE] Unable to acquire CPU wake lock: " + e.getMessage());
        }
    }

    private void releaseCpuWakeLock() {
        try {
            if (cpuWakeLock != null && cpuWakeLock.isHeld()) {
                cpuWakeLock.release();
                Log.i(TAG, "[BACKGROUND_ATTENDANCE] Partial CPU wake lock released.");
            }
        } catch (Exception e) {
            Log.w(TAG, "[BACKGROUND_ATTENDANCE] Unable to release CPU wake lock: " + e.getMessage());
        } finally {
            cpuWakeLock = null;
        }
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(
                    CHANNEL_ID,
                    "Smart Workforce Office Location Service",
                    NotificationManager.IMPORTANCE_LOW
            );
            channel.setDescription("Monitors office attendance location in background");
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) nm.createNotificationChannel(channel);
        }
    }

    private Notification buildNotification(String contentText) {
        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setContentTitle("Smart Workforce Attendance")
                .setContentText(contentText)
                .setSmallIcon(android.R.drawable.ic_menu_compass)
                .setPriority(NotificationCompat.PRIORITY_LOW)
                .setOngoing(true)
                .build();
    }

    private void startLocationUpdates() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED &&
                ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_COARSE_LOCATION) != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "Location permissions missing. Stopping OfficeLocationService.");
            stopSelf();
            return;
        }

        LocationRequest locationRequest = new LocationRequest.Builder(Priority.PRIORITY_HIGH_ACCURACY, 5000)
                .setMinUpdateIntervalMillis(2500)
                .setMaxUpdateDelayMillis(5000)
                .setWaitForAccurateLocation(true)
                .build();

        locationCallback = new LocationCallback() {
            @Override
            public void onLocationResult(LocationResult locationResult) {
                if (locationResult == null) return;
                for (Location location : locationResult.getLocations()) {
                    if (location != null) processLocationUpdate(location);
                }
            }
        };

        try {
            fusedLocationClient.requestLocationUpdates(locationRequest, locationCallback, Looper.getMainLooper());
            Log.i(TAG, "Fused high-accuracy location updates requested every 5s (min 2.5s), including screen-off operation.");
        } catch (SecurityException se) {
            Log.e(TAG, "SecurityException requesting location updates: " + se.getMessage(), se);
            stopSelf();
        } catch (Exception e) {
            Log.e(TAG, "Exception requesting location updates: " + e.getMessage(), e);
            stopSelf();
        }
    }

    private void publishLiveLocationIfDue(double latitude, double longitude, float accuracy, long timestamp) {
        SharedPreferences prefs = getSharedPreferences(OfficeGeofenceHelper.PREFS_NAME, MODE_PRIVATE);
        long now = System.currentTimeMillis();
        long lastAttempt = prefs.getLong("native_live_location_last_attempt", 0L);
        if (now - lastAttempt < 30000L) return;

        FirebaseUser user = FirebaseAuth.getInstance().getCurrentUser();
        if (user == null) {
            Log.w(TAG, "Native live location skipped: authenticated Firebase session is not ready.");
            return;
        }

        // Throttle attempts, not successful writes, to avoid creating a request for every GPS fix.
        prefs.edit().putLong("native_live_location_last_attempt", now).apply();
        user.getIdToken(false).addOnSuccessListener(tokenResult -> {
            String idToken = tokenResult != null ? tokenResult.getToken() : null;
            if (idToken == null || idToken.isEmpty()) return;
            String serverUrl = prefs.getString("server_url", "");
            if (serverUrl == null || serverUrl.trim().isEmpty()) {
                Log.w(TAG, "Native live location skipped: API server URL is missing.");
                return;
            }
            final String endpoint = serverUrl.replaceAll("/+$", "") + "/api/native-live-location";
            new Thread(() -> {
                HttpURLConnection connection = null;
                try {
                    URL url = new URL(endpoint);
                    connection = (HttpURLConnection) url.openConnection();
                    connection.setRequestMethod("POST");
                    connection.setConnectTimeout(10000);
                    connection.setReadTimeout(10000);
                    connection.setDoOutput(true);
                    connection.setRequestProperty("Authorization", "Bearer " + idToken);
                    connection.setRequestProperty("Content-Type", "application/json; charset=utf-8");

                    JSONObject payload = new JSONObject();
                    payload.put("latitude", latitude);
                    payload.put("longitude", longitude);
                    payload.put("accuracy", accuracy);
                    payload.put("timestamp", timestamp);
                    byte[] body = payload.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
                    connection.setFixedLengthStreamingMode(body.length);
                    try (OutputStream output = connection.getOutputStream()) {
                        output.write(body);
                    }
                    int status = connection.getResponseCode();
                    if (status >= 200 && status < 300) {
                        Log.d(TAG, "Authenticated native live location published.");
                    } else {
                        Log.w(TAG, "Native live location publish failed with HTTP " + status);
                    }
                } catch (Exception e) {
                    Log.w(TAG, "Native live location publish failed; a later GPS fix will retry: " + e.getMessage());
                } finally {
                    if (connection != null) connection.disconnect();
                }
            }, "ExfinLiveLocationUpload").start();
        }).addOnFailureListener(error ->
                Log.w(TAG, "Could not refresh native Firebase ID token for live location: " + error.getMessage()));
    }

    private void processLocationUpdate(Location location) {
        if (location == null) return;

        double lat = location.getLatitude();
        double lng = location.getLongitude();
        float accuracy = location.getAccuracy();
        long time = location.getTime() > 0 ? location.getTime() : System.currentTimeMillis();
        double distance = OfficeGeofenceHelper.calculateDistance(lat, lng, OfficeGeofenceHelper.OFFICE_LAT, OfficeGeofenceHelper.OFFICE_LNG);

        OfficeGeofenceHelper.saveLastLocationDiagnostic(this, lat, lng, accuracy, time, distance);

        if (!location.hasAccuracy() || accuracy > OfficeGeofenceHelper.MAX_USABLE_ACCURACY_METERS
                || location.getTime() <= 0L
                || Math.abs(System.currentTimeMillis() - location.getTime()) > OfficeGeofenceHelper.MAX_ATTENDANCE_LOCATION_AGE_MS) {
            // An unusable sample breaks the consecutive sequence.
            consecutiveOutsideCount = 0;
            firstOutsideConfirmationTime = 0L;
            lastOutsideConfirmationTime = 0L;
            Log.d(TAG, "Ignoring stale/inaccurate location update for attendance boundary confirmation.");
            return;
        }

        // Map reporting is deliberately separate from attendance transition processing.
        // Publish at a controlled cadence; this method never writes attendance records.
        publishLiveLocationIfDue(lat, lng, accuracy, time);

        JSONObject activeSession = OfficeGeofenceHelper.getActiveSession(this);

        // A finalized session belongs only to the current attendance day. Keep the
        // native monitor alive after checkout, but allow a new day to become eligible
        // for automatic check-in without requiring the employee to open the app.
        if (activeSession != null) {
            String storedSessionDate = activeSession.optString("date", "");
            String todayDate = new java.text.SimpleDateFormat("yyyy-MM-dd", java.util.Locale.US)
                    .format(new java.util.Date());
            if (!todayDate.equals(storedSessionDate)) {
                activeSession = null;
            }
        }

        if (activeSession == null) {
            // Current location inside the office is not proof of a new 25m entry.
            // Do not check in merely because MainActivity opened and the service
            // received its first location fix. Require a persisted primary-25m ENTER.
            android.content.SharedPreferences attendancePrefs =
                    getSharedPreferences(OfficeGeofenceHelper.PREFS_NAME, MODE_PRIVATE);
            long pendingEnterTimestamp = attendancePrefs.getLong(
                    OfficeGeofenceHelper.PREF_PENDING_ENTER_CANDIDATE_TIMESTAMP, 0L);
            long now = System.currentTimeMillis();
            boolean hasFreshEnterEvent = pendingEnterTimestamp > 0L
                    && pendingEnterTimestamp <= now + 30000L
                    && now - pendingEnterTimestamp <= OfficeGeofenceHelper.MAX_PENDING_ENTER_CANDIDATE_AGE_MS;

            if (hasFreshEnterEvent
                    && distance <= OfficeGeofenceHelper.AUTHORITATIVE_RADIUS_METERS
                    && OfficeGeofenceHelper.isLocationTrustworthyForCheckIn(location)) {
                Log.i(TAG, "[AUTO_CHECKIN_BACKGROUND] Verified fresh primary-25m ENTER candidate; original boundary timestamp=" + pendingEnterTimestamp);
                OfficeGeofenceHelper.evaluateAttendanceDecision(
                        this,
                        location,
                        "NATIVE_BACKGROUND_GEOFENCE_ENTER_VERIFY",
                        com.google.android.gms.location.Geofence.GEOFENCE_TRANSITION_ENTER,
                        null,
                        null
                );
            } else {
                Log.i(TAG, "[AUTO_CHECKIN_BACKGROUND] No fresh primary-25m ENTER event; current inside location alone cannot create check-in. Monitoring continues.");
            }
            return;
        }

        String sessionState = activeSession.optString("sessionState", "ACTIVE");

        if ("ACTIVE".equalsIgnoreCase(sessionState)) {
            boolean confidentlyOutside = OfficeGeofenceHelper.isConfidentlyOutsideForAttendance(location, distance);
            if (confidentlyOutside) {
                long candidateTimestamp = getPendingExitCandidateTimestamp(activeSession, time);
                if (candidateTimestamp <= 0) candidateTimestamp = time;
                latchPendingExitCandidate(this, activeSession, candidateTimestamp);

                if (lastOutsideConfirmationTime > 0L && time - lastOutsideConfirmationTime > MAX_OUTSIDE_CONFIRMATION_GAP_MS) {
                    consecutiveOutsideCount = 0;
                    firstOutsideConfirmationTime = 0L;
                }
                if (consecutiveOutsideCount == 0) firstOutsideConfirmationTime = time;
                consecutiveOutsideCount++;
                lastOutsideConfirmationTime = time;
                consecutiveInsideCount = 0;
                long confirmedSpan = time - firstOutsideConfirmationTime;
                Log.i(TAG, "Confidence-qualified outside sample: distance=" + Math.round(distance)
                        + "m accuracy=" + Math.round(accuracy) + "m count=" + consecutiveOutsideCount
                        + "/" + REQUIRED_OUTSIDE_CONFIRMATIONS + " span=" + confirmedSpan + "ms");

                if (consecutiveOutsideCount >= REQUIRED_OUTSIDE_CONFIRMATIONS
                        && confirmedSpan >= MIN_OUTSIDE_CONFIRMATION_WINDOW_MS) {
                    long authoritativeExitTimestamp = getPendingExitCandidateTimestamp(activeSession, candidateTimestamp);
                    if (authoritativeExitTimestamp <= 0) authoritativeExitTimestamp = firstOutsideConfirmationTime;
                    consecutiveOutsideCount = 0;
                    firstOutsideConfirmationTime = 0L;
                    lastOutsideConfirmationTime = 0L;
                    Log.i(TAG, "[NATIVE ATTENDANCE] Stable confidence-qualified exit confirmed; preserving first candidate timestamp=" + authoritativeExitTimestamp + "; confirmation=" + time);
                    OfficeGeofenceHelper.processExitTransition(
                            this, location, "NATIVE_FUSED_LOCATION", "FUSED_CURRENT",
                            null, null, authoritativeExitTimestamp
                    );
                    clearPendingExitCandidate(this);
                }
            } else {
                // Uncertainty overlaps the 25m boundary: not proof of leaving.
                consecutiveOutsideCount = 0;
                firstOutsideConfirmationTime = 0L;
                lastOutsideConfirmationTime = 0L;
                consecutiveInsideCount++;
                clearPendingExitCandidate(this);
            }
        } else if ("PENDING_EXIT_CONFIRMATION".equalsIgnoreCase(sessionState)
                || "PENDING_AUTO_CHECKOUT".equalsIgnoreCase(sessionState)
                || OfficeGeofenceHelper.STATE_EXIT_PROMPT_RESOLVED_OUTSIDE.equalsIgnoreCase(sessionState)
                || "RETURNING_TO_OFFICE".equalsIgnoreCase(sessionState)) {
            if (distance <= OfficeGeofenceHelper.AUTHORITATIVE_RADIUS_METERS) {
                consecutiveInsideCount++;
                consecutiveOutsideCount = 0;
                Log.i(TAG, "Returned inside 25m office boundary: " + Math.round(distance) + "m (count: " + consecutiveInsideCount + "/" + REQUIRED_INSIDE_CONFIRMATIONS + ")");

                if (consecutiveInsideCount >= REQUIRED_INSIDE_CONFIRMATIONS) {
                    consecutiveInsideCount = 0;
                    clearPendingExitCandidate(this);
                    Log.i(TAG, "[NATIVE ATTENDANCE] Stable 25m return to office confirmed.");
                    OfficeGeofenceHelper.processReturnTransition(this, location, "NATIVE_FUSED_LOCATION_RETURN", null, null);
                }
            } else {
                consecutiveInsideCount = 0;
            }
        } else if ("CHECKED_OUT".equalsIgnoreCase(sessionState) || "FINALIZED".equalsIgnoreCase(sessionState)) {
            // Do NOT stop the native monitor after checkout. It must remain alive in
            // the background so the next attendance day can auto-check-in without
            // requiring the employee to open the app. The date guard above prevents
            // the finalized current-day record from creating another check-in today.
            clearPendingExitCandidate(this);
            consecutiveOutsideCount = 0;
            consecutiveInsideCount = 0;
            firstOutsideConfirmationTime = 0L;
            lastOutsideConfirmationTime = 0L;
            Log.i(TAG, "Session is finalized for today; continuing native background monitoring for the next attendance day.");
        }
    }

    private long getPendingExitCandidateTimestamp(JSONObject activeSession, long fallbackTimestamp) {
        SharedPreferences prefs = getSharedPreferences(OfficeGeofenceHelper.PREFS_NAME, Context.MODE_PRIVATE);
        long candidate = prefs.getLong(KEY_PENDING_EXIT_CANDIDATE_TIMESTAMP, 0L);
        String candidateSessionId = prefs.getString(KEY_PENDING_EXIT_CANDIDATE_SESSION_ID, "");
        String candidateDate = prefs.getString(KEY_PENDING_EXIT_CANDIDATE_DATE, "");
        String sessionId = activeSession != null ? activeSession.optString("attendanceId", "") : "";
        String sessionDate = activeSession != null ? activeSession.optString("date", "") : "";

        long candidateAge = candidate > 0L ? Math.abs(System.currentTimeMillis() - candidate) : Long.MAX_VALUE;
        if (candidate > 0 && candidateAge <= 120000L
                && (candidateSessionId.isEmpty() || candidateSessionId.equals(sessionId))
                && (candidateDate.isEmpty() || candidateDate.equals(sessionDate))) {
            return candidate;
        }
        if (candidate > 0L) clearPendingExitCandidate(this);
        return fallbackTimestamp;
    }

    private void latchPendingExitCandidate(Context context, JSONObject activeSession, long timestamp) {
        if (context == null || timestamp <= 0) return;
        SharedPreferences prefs = context.getSharedPreferences(OfficeGeofenceHelper.PREFS_NAME, Context.MODE_PRIVATE);
        String sessionId = activeSession != null ? activeSession.optString("attendanceId", "") : "";
        String sessionDate = activeSession != null ? activeSession.optString("date", "") : "";
        long existing = prefs.getLong(KEY_PENDING_EXIT_CANDIDATE_TIMESTAMP, 0L);
        String existingSessionId = prefs.getString(KEY_PENDING_EXIT_CANDIDATE_SESSION_ID, "");
        long existingAge = existing > 0L ? Math.abs(System.currentTimeMillis() - existing) : Long.MAX_VALUE;
        if (existing > 0 && existingAge <= 120000L
                && (existingSessionId.isEmpty() || existingSessionId.equals(sessionId))) return;
        if (existing > 0L) clearPendingExitCandidate(context);

        prefs.edit()
                .putLong(KEY_PENDING_EXIT_CANDIDATE_TIMESTAMP, timestamp)
                .putString(KEY_PENDING_EXIT_CANDIDATE_SESSION_ID, sessionId)
                .putString(KEY_PENDING_EXIT_CANDIDATE_DATE, sessionDate)
                .apply();
        Log.i(TAG, "[NATIVE ATTENDANCE] Latched first trustworthy outside timestamp=" + timestamp + " for session=" + sessionId);
    }

    private static void clearPendingExitCandidate(Context context) {
        if (context == null) return;
        SharedPreferences prefs = context.getSharedPreferences(OfficeGeofenceHelper.PREFS_NAME, Context.MODE_PRIVATE);
        prefs.edit()
                .remove(KEY_PENDING_EXIT_CANDIDATE_TIMESTAMP)
                .remove(KEY_PENDING_EXIT_CANDIDATE_SESSION_ID)
                .remove(KEY_PENDING_EXIT_CANDIDATE_DATE)
                .apply();
    }

    /**
     * Some Android/OEM task managers terminate or detach background work when the
     * user swipes the app task away. Keep the geofence receiver registered and
     * schedule one foreground-service recovery start after task removal. This is
     * a recovery guard, not a polling loop; START_STICKY remains the normal path.
     */
    @Override
    public void onTaskRemoved(Intent rootIntent) {
        Log.w(TAG, "[BACKGROUND_ATTENDANCE] App task removed from Recents; preserving native geofence and scheduling service recovery.");
        try {
            OfficeGeofenceHelper.registerOfficeGeofence(getApplicationContext());
        } catch (Exception e) {
            Log.w(TAG, "[BACKGROUND_ATTENDANCE] Geofence re-registration after task removal failed: " + e.getMessage());
        }

        try {
            Intent restartIntent = new Intent(getApplicationContext(), OfficeLocationService.class);
            int flags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                flags |= PendingIntent.FLAG_IMMUTABLE;
            }

            PendingIntent restartPendingIntent;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                restartPendingIntent = PendingIntent.getForegroundService(
                        getApplicationContext(), 2503, restartIntent, flags);
            } else {
                restartPendingIntent = PendingIntent.getService(
                        getApplicationContext(), 2503, restartIntent, flags);
            }

            AlarmManager alarmManager = (AlarmManager) getSystemService(Context.ALARM_SERVICE);
            if (alarmManager != null) {
                long recoveryAt = SystemClock.elapsedRealtime() + 10_000L;
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                    alarmManager.setAndAllowWhileIdle(
                            AlarmManager.ELAPSED_REALTIME_WAKEUP, recoveryAt, restartPendingIntent);
                } else {
                    alarmManager.set(
                            AlarmManager.ELAPSED_REALTIME_WAKEUP, recoveryAt, restartPendingIntent);
                }
                Log.i(TAG, "[BACKGROUND_ATTENDANCE] One-shot native location-service recovery scheduled.");
            }

            // Reassert the already-running foreground service immediately. If the
            // process is removed after this callback, the one-shot alarm and
            // START_STICKY provide independent recovery paths.
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                startForegroundService(new Intent(this, OfficeLocationService.class));
            } else {
                startService(new Intent(this, OfficeLocationService.class));
            }
        } catch (Exception e) {
            Log.w(TAG, "[BACKGROUND_ATTENDANCE] Immediate service recovery could not be requested: " + e.getMessage());
        }

        super.onTaskRemoved(rootIntent);
    }

    @Override
    public void onDestroy() {
        releaseCpuWakeLock();
        super.onDestroy();
        isServiceRunning = false;
        Log.i(TAG, "OfficeLocationService destroyed.");
        if (fusedLocationClient != null && locationCallback != null) {
            try {
                fusedLocationClient.removeLocationUpdates(locationCallback);
            } catch (Exception e) {
                Log.e(TAG, "Error removing location updates: " + e.getMessage());
            }
        }
    }

    @Nullable
    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}