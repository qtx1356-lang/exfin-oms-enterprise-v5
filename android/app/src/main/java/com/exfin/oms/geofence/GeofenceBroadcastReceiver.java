package com.exfin.oms.geofence;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.location.Location;
import android.util.Log;

import com.google.android.gms.location.Geofence;
import com.google.android.gms.location.GeofenceStatusCodes;
import com.google.android.gms.location.GeofencingEvent;

import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Intercepts Google Play Services geofence wake-up transitions even when the app is killed,
 * backgrounded, or screen is locked.
 */
public class GeofenceBroadcastReceiver extends BroadcastReceiver {
    private static final String TAG = "GeofenceReceiver";
    private static final String PREF_PENDING_EXIT_CANDIDATE_TIMESTAMP = "pending_exit_candidate_timestamp";
    private static final String PREF_PENDING_EXIT_CANDIDATE_DATE = "pending_exit_candidate_date";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null || context == null) return;

        GeofencingEvent geofencingEvent = GeofencingEvent.fromIntent(intent);
        if (geofencingEvent == null) {
            Log.e(TAG, "GeofencingEvent is null");
            return;
        }
        if (geofencingEvent.hasError()) {
            String errorMessage = GeofenceStatusCodes.getStatusCodeString(geofencingEvent.getErrorCode());
            Log.e(TAG, "Geofence error code: " + geofencingEvent.getErrorCode() + " (" + errorMessage + ")");
            OfficeGeofenceHelper.recordNativeError(context, "GeofenceReceiver Error: " + errorMessage);
            return;
        }

        int transitionType = geofencingEvent.getGeofenceTransition();
        Location triggerLocation = geofencingEvent.getTriggeringLocation();
        List<Geofence> triggeringGeofences = geofencingEvent.getTriggeringGeofences();
        List<String> triggeringGeofenceIds = new java.util.ArrayList<>();
        if (triggeringGeofences != null) {
            for (Geofence geofence : triggeringGeofences) {
                if (geofence != null && geofence.getRequestId() != null) {
                    triggeringGeofenceIds.add(geofence.getRequestId());
                }
            }
        }

        String transitionName = transitionType == Geofence.GEOFENCE_TRANSITION_ENTER ? "ENTER" :
                (transitionType == Geofence.GEOFENCE_TRANSITION_EXIT ? "EXIT" : "DWELL");
        long eventTs = (triggerLocation != null && triggerLocation.getTime() > 0)
                ? triggerLocation.getTime() : System.currentTimeMillis();
        Log.i(TAG, "[GEOFENCE_EVENT_RECEIVED] transition=" + transitionName +
                " timestamp=" + eventTs + " geofenceId=" + triggeringGeofenceIds);

        final PendingResult pendingResult = goAsync();
        final AtomicBoolean finishedFlag = new AtomicBoolean(false);

        if ((transitionType == Geofence.GEOFENCE_TRANSITION_ENTER || transitionType == Geofence.GEOFENCE_TRANSITION_DWELL) &&
                triggeringGeofenceIds != null && triggeringGeofenceIds.contains(OfficeGeofenceHelper.GEOFENCE_ID_PRIMARY_25M)) {
            // Save the primary 25m boundary event immediately, before async GPS verification.
            // This write is local-only and succeeds even with mobile data/Wi-Fi disabled.
            OfficeGeofenceHelper.recordPendingEnterCandidate(context, eventTs);
        }

        if (transitionType == Geofence.GEOFENCE_TRANSITION_EXIT) {
            // A Play Services EXIT is only a wake-up hint. It must not persist an
            // exit timestamp or create an attendance event: indoor GPS drift can
            // trigger the hardware boundary while the employee remains in the office.
            Log.i(TAG, "[GEOFENCE_EVENT_RECEIVED] EXIT is wake-up only; multi-sample verifier owns attendance.");
            OfficeLocationService.start(context);
            pendingResult.finish();
            return;
        }

        OfficeGeofenceHelper.handleNativeGeofenceTransition(
                context, transitionType, triggerLocation, triggeringGeofenceIds, pendingResult);
    }
}
