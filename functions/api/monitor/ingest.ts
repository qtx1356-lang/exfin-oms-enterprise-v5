import {
  verifyCaller,
  isCallerActive,
  findApprovedEmployee,
  setDoc,
  queryByField,
  decodeDoc,
  type VideoEnv,
} from '../video/routeShared';

type Env = VideoEnv;

function reply(data: unknown, status = 200) {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      'content-type': 'application/json; charset=utf-8',
      'cache-control': 'no-store',
      'access-control-allow-origin': '*',
      'access-control-allow-headers': 'Authorization, Content-Type',
      'access-control-allow-methods': 'GET, POST, OPTIONS',
    },
  });
}

function cleanEvent(value: any) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return null;
  const timestamp = String(value.timestamp || '');
  const time = Date.parse(timestamp);
  if (!Number.isFinite(time) || Math.abs(Date.now() - time) > 24 * 60 * 60 * 1000) return null;
  const state = String(value.state || '');
  if (!['ACTIVE', 'IDLE', 'LOCKED', 'SESSION_START', 'SESSION_END'].includes(state)) return null;
  const processName = String(value.processName || '').replace(/[^a-zA-Z0-9._-]/g, '').slice(0, 96);
  const idleSeconds = Number(value.idleSeconds || 0);
  if (!Number.isFinite(idleSeconds) || idleSeconds < 0 || idleSeconds > 86400) return null;
  return { timestamp: new Date(time).toISOString(), state, processName, idleSeconds: Math.floor(idleSeconds) };
}

export async function onRequestOptions() {
  return reply({}, 204);
}

export async function onRequestPost({ request, env }: { request: Request; env: Env }) {
  try {
    const caller = await verifyCaller(request, env);
    if (!caller || caller.isAdmin || !(await isCallerActive(env, caller))) {
      return reply({ success: false, error: 'An active employee sign-in is required.' }, 401);
    }
    const employee = await findApprovedEmployee(env, caller.uid);
    if (!employee) return reply({ success: false, error: 'Approved employee profile not found.' }, 403);

    const body = await request.json() as any;
    if (!Array.isArray(body?.events) || body.events.length < 1 || body.events.length > 30) {
      return reply({ success: false, error: 'Submit between 1 and 30 activity events.' }, 400);
    }
    const events = body.events.map(cleanEvent);
    if (events.some((event: any) => !event)) {
      return reply({ success: false, error: 'One or more activity events are invalid.' }, 400);
    }

    const employeeCode = String(employee.data.employeeCode || '').slice(0, 40);
    const id = crypto.randomUUID();
    await setDoc(env, 'desktop_monitor_batches', id, {
      employeeUid: caller.uid,
      employeeCode,
      employeeName: String(employee.data.name || employee.data.fullName || '').slice(0, 120),
      receivedAt: new Date().toISOString(),
      events,
      source: 'EXFIN_WINDOWS_MONITOR',
      schemaVersion: 1,
    });
    return reply({ success: true, accepted: events.length, batchId: id });
  } catch (error) {
    console.error('[DESKTOP MONITOR] ingest failed', error);
    return reply({ success: false, error: 'Activity upload failed. Please retry later.' }, 500);
  }
}

export async function onRequestGet({ request, env }: { request: Request; env: Env }) {
  try {
    const caller = await verifyCaller(request, env);
    if (!caller?.isAdmin || !(await isCallerActive(env, caller))) {
      return reply({ success: false, error: 'Authorised admin access is required.' }, 403);
    }
    const url = new URL(request.url);
    const employeeCode = String(url.searchParams.get('employeeCode') || '').trim().slice(0, 40);
    if (!employeeCode) return reply({ success: false, error: 'employeeCode is required.' }, 400);
    const docs = await queryByField(env, 'desktop_monitor_batches', 'employeeCode', employeeCode, 100);
    return reply({
      success: true,
      batches: docs.map((doc: any) => {
        const data = decodeDoc(doc);
        return {
          id: String(doc.name || '').split('/').pop(),
          employeeCode: data.employeeCode,
          employeeName: data.employeeName,
          receivedAt: data.receivedAt,
          events: data.events,
        };
      }),
    });
  } catch (error) {
    console.error('[DESKTOP MONITOR] admin read failed', error);
    return reply({ success: false, error: 'Could not load monitor activity.' }, 500);
  }
}
