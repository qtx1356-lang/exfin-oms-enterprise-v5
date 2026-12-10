# EXFIN OMS Windows Monitoring Agent

Current Windows agent release: **v0.2.7**.

A small native Win32 C++ program for company-provided Windows computers. It is separate from the Android app and browser attendance portal.

## Employee experience
- The monitoring window opens at Windows sign-in; no employee email, Login ID or password is requested.
- First launch asks for the employee's name and mobile number and displays the monitoring notice.
- The request is submitted as pending. Monitoring remains disabled until an Admin or Super Admin approves it in **Admin → Monitoring → Desktop Monitoring**.
- The agent checks approval automatically. After approval, each Windows startup opens a work-location prompt: Office or Work From Home. The employee confirms the selection before the session starts.
- After confirmation, the agent starts monitoring and automatically minimizes to the Windows system tray. Double-click its tray icon to reopen the status window. Closing/minimizing the window does not stop monitoring.
- There is no employee-facing Stop monitoring button. Monitoring continues until Windows shuts down; the agent starts again at the next Windows sign-in.


- Version 0.2.7 checks GitHub Releases at agent startup and offers the signed-hash-verified update when a newer release is available.

## Monitoring behavior
- Work hours are recorded as continuous startup-to-shutdown sessions. The employee's confirmed location (Office or Work From Home) is attached to the session. Idle time is included; the 5-minute idle state is a separate activity signal and does not reduce work-hour totals.
- Each session is updated with a heartbeat every 60 seconds and closed at normal Windows shutdown. If Windows loses power or is forcibly stopped, the next startup closes the prior session at its last reliable heartbeat.
- Sends session start/end/heartbeat timestamps, location, duration, computer name, and the existing active/idle state plus foreground application executable name over HTTPS.
- Queues activity samples locally using Windows DPAPI encryption when the network is unavailable, then retries upload.
- Does not collect screenshots, keystrokes, passwords, clipboard, browser page contents or window titles.

## Authentication and security
- Uses Firebase Anonymous Authentication internally to give each installed computer a restricted device identity. This is not an employee sign-in and requires no employee password.
- Firebase Anonymous Authentication must be enabled for \`exfin-oms-production\`.
- Firestore rules restrict pending registration creation and status reads to the device identity; only Admin/Super Admin can approve or reject; activity uploads require approved status.
- The agent cannot access attendance, geofence, location or employee HR documents.
- The executable is currently unsigned; review endpoint protection and code signing before broad distribution.

## Build and pilot
GitHub Actions builds the x64 executable and publishes it as a workflow artifact. Pushing a tag named `windows-agent-vX.Y.Z` builds a versioned GitHub Release; the agent checks the latest release at startup, prompts the employee, downloads over HTTPS, verifies the release SHA-256, then replaces and restarts the executable. Before production use:
1. Review and publish the additive desktop monitoring rules to Firebase project \`exfin-oms-production\`.
2. Enable Firebase Anonymous Authentication in that project.
3. Pilot registration, Admin approval/rejection, approval polling, activity upload, restart behavior, offline retry and Stop behavior on one company-owned Windows PC.
4. Pilot Office and Work From Home selection, startup-to-shutdown duration, normal shutdown closure, unexpected-power-loss recovery, admin totals and automatic update verification.
5. Confirm Admin and Super Admin access and verify that no desktop monitoring changes affect Android, attendance, geofencing, Android updater, notifications, LiveKit or employee/admin portals.

The existing Android app, package ID, attendance, 25-metre geofence, location system, updater, LiveKit and employee/admin portal behavior are intentionally untouched.
