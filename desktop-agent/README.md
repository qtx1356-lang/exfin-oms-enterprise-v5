# EXFIN OMS Windows Monitoring Agent

This is a small native Win32 C++ companion, separate from the Android app and browser attendance portal.

## Current behavior
- Employee signs in with the existing EXFIN email or Login ID and password.
- Password is used only for Firebase Authentication and is not saved.
- The Firebase refresh token is protected with Windows DPAPI for the current Windows user.
- Monitoring starts only after the employee acknowledges the on-screen notice.
- After consent, the agent registers itself to start at Windows sign-in.
- Samples once per minute and marks the computer idle after 5 minutes without input.
- Queues activity events locally using DPAPI encryption when the network is unavailable, then retries upload on later samples.
- Uploads timestamps, active/idle state, computer name and foreground process executable name over HTTPS.
- Does not collect screenshots, keystrokes, clipboard, passwords, browser page contents or window titles.
- Stop clears the consent flag and Windows login startup entry.

## Build
The GitHub Actions workflow `.github/workflows/windows-monitor-agent.yml` builds the x64 executable with MSVC and publishes it as a workflow artifact. It reports the exact executable size in the build log.

## Required production setup
1. Publish the additive rules in `firestore.rules` to the `exfin-oms-production` Firebase project.
2. Confirm employee registration documents are keyed by Firebase UID and use an approved status supported by the rule.
3. Verify Firebase Authentication email/password is enabled for employee accounts.
4. Run a supervised pilot with test employee accounts and validate login, consent, event upload, admin visibility, token refresh, stop/restart and offline retry behavior.
5. Review the unsigned executable with endpoint protection before broad rollout. Code signing is not configured in this repository.

The existing Android app, package ID, attendance, 25-metre geofence, location system, updater, LiveKit and employee/admin portal behavior are intentionally untouched.
