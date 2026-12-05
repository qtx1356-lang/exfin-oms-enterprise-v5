# EXFIN OMS Windows Desktop

Isolated Windows 10/11 companion using Electron, React and TypeScript.

## Current scaffold
- Starts automatically at Windows sign-in.
- Shows an employee notice; monitoring is paused until the employee acknowledges it and chooses Start monitoring.
- Uses a 5-minute idle threshold and samples once per minute.
- Records foreground application process names and active/idle state only.
- Does not capture screenshots, keystrokes, clipboard, passwords, browser contents or window titles.
- Tasks and activity remain local on this PC. Cloud/Firebase sync and admin reports are disabled in this development scaffold.

## Run on Windows
1. Install Node.js 22 LTS.
2. Run npm install in this folder.
3. Run npm run dev.
4. Build a Windows installer with npm run dist:win.

## Production rollout gates
Before distribution, add Firebase Authentication using approved client configuration, a server-mediated ingestion API, restrictive role-based rules for dedicated desktop activity collections, employee self-access, admin authorization, retention/deletion controls, audit logging, offline sync/retry, signed installer/update delivery and Windows account testing. Do not embed service-account credentials.

No root package files, Cloudflare configuration, Android files, Firebase rules, attendance/geofence services, or existing portals are changed by this workspace.
