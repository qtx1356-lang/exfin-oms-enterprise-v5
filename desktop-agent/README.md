# EXFIN OMS Windows Monitoring Agent

A small native Win32 C++ program for company-provided Windows computers. It is separate from the Android app and browser attendance portal.

## Employee experience
- The monitoring window opens at Windows sign-in; no employee email, Login ID or password is requested.
- First launch asks for the employee's name and mobile number and displays the monitoring notice.
- The request is submitted as pending. Monitoring remains disabled until an Admin or Super Admin approves it in **Admin → Monitoring → Desktop Monitoring**.
- The agent checks approval automatically. After approval, monitoring starts and is enabled at later Windows sign-ins.
- Stop disables monitoring and removes the automatic Windows startup entry.

## Monitoring behavior
- Samples once per minute and marks the computer idle after 5 minutes without keyboard/mouse activity.
- Sends active/idle state, timestamps, computer name and foreground application executable name over HTTPS.
- Queues activity samples locally using Windows DPAPI encryption when the network is unavailable, then retries upload.
- Does not collect screenshots, keystrokes, passwords, clipboard, browser page contents or window titles.

## Authentication and security
- Uses Firebase Anonymous Authentication internally to give each installed computer a restricted device identity. This is not an employee sign-in and requires no employee password.
- Firebase Anonymous Authentication must be enabled for \`exfin-oms-production\`.
- Firestore rules restrict pending registration creation and status reads to the device identity; only Admin/Super Admin can approve or reject; activity uploads require approved status.
- The agent cannot access attendance, geofence, location or employee HR documents.
- The executable is currently unsigned; review endpoint protection and code signing before broad distribution.

## Build and pilot
GitHub Actions builds the x64 executable and publishes it as a workflow artifact. Before production use:
1. Review and publish the additive desktop monitoring rules to Firebase project \`exfin-oms-production\`.
2. Enable Firebase Anonymous Authentication in that project.
3. Pilot registration, Admin approval/rejection, approval polling, activity upload, restart behavior, offline retry and Stop behavior on one company-owned Windows PC.
4. Confirm Admin and Super Admin access and verify that no desktop monitoring changes affect Android, attendance, geofencing, updater, notifications, LiveKit or employee/admin portals.

The existing Android app, package ID, attendance, 25-metre geofence, location system, updater, LiveKit and employee/admin portal behavior are intentionally untouched.
