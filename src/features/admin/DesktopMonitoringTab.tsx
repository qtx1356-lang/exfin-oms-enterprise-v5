import React, { useEffect, useMemo, useState } from 'react';
import { Activity, Clock3, Monitor, RefreshCw, ShieldCheck, Download, AlertTriangle } from 'lucide-react';
import { collection, doc, limit, onSnapshot, orderBy, query, serverTimestamp, updateDoc } from 'firebase/firestore';
import { getActiveDb } from '../../services/firebase/config';
import { Card } from '../../components/ui/Card';
import exfinLogo from '../../assets/images/exfin-handshake-logo.svg';

type Device = {
  uid: string; employeeCode?: string; employeeName?: string; computerName?: string;
  agentVersion?: string; status?: string; lastSeenAt?: any;
};
type Registration = { uid: string; name?: string; mobile?: string; computerName?: string; status?: string; createdAt?: any };
type EventRow = {
  uid: string; employeeCode?: string; sampledAt?: any; state?: 'active' | 'idle';
  idleSeconds?: number; foregroundProcess?: string; computerName?: string;
};
type WorkSession = {
  uid: string; employeeCode?: string; employeeName?: string; computerName?: string;
  location?: 'office' | 'work_from_home'; status?: string; startAt?: any; endAt?: any;
  lastHeartbeatAt?: any; durationSeconds?: number; bootAt?: any;
};
const asDate = (value: any): Date | null => {
  if (!value) return null;
  if (typeof value.toDate === 'function') return value.toDate();
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? null : date;
};
const formatTime = (value: any) => {
  const date = asDate(value);
  if (!date) return '—';
  const day = String(date.getDate()).padStart(2, '0');
  const month = String(date.getMonth() + 1).padStart(2, '0');
  const year = date.getFullYear();
  const time = date.toLocaleTimeString('en-IN', { hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: true });
  return `${day}-${month}-${year} ${time}`;
};
const matchesText = (value: string, filter: string) => !filter.trim() || value.toLowerCase().includes(filter.trim().toLowerCase());
const matchesDateRange = (value: any, from: string, to: string) => {
  const date = asDate(value);
  if (!date) return !from && !to;
  const day = new Date(date.getFullYear(), date.getMonth(), date.getDate()).getTime();
  const fromDay = from ? new Date(`${from}T00:00:00`).getTime() : null;
  const toDay = to ? new Date(`${to}T23:59:59`).getTime() : null;
  return (fromDay === null || day >= fromDay) && (toDay === null || day <= toDay);
};
const FilterInput: React.FC<{ value: string; onChange: (value: string) => void; placeholder: string }> = ({ value, onChange, placeholder }) => (
  <input value={value} onChange={event => onChange(event.target.value)} placeholder={placeholder}
    className="min-w-[170px] rounded-md border border-purple-400/20 bg-black/20 px-3 py-2 text-xs text-white placeholder:text-purple-200/40 outline-none focus:border-cyan-400/50" />
);
const FilterDate: React.FC<{ value: string; onChange: (value: string) => void; label: string }> = ({ value, onChange, label }) => (
  <label className="flex items-center gap-2 text-xs text-purple-200/60">{label}
    <input type="date" value={value} onChange={event => onChange(event.target.value)} className="rounded-md border border-purple-400/20 bg-[#190A35] px-2 py-2 text-xs text-white" />
  </label>
);

type SessionRange = { start: number; end: number };
const sessionRange = (session: WorkSession): SessionRange | null => {
  const recordedStart = asDate(session.startAt);
  if (!recordedStart) return null;
  // A session must never accrue time before the Windows boot that created it.
  // This also protects totals if a stale/overlapping record accidentally spans a reboot.
  const bootAt = asDate(session.bootAt);
  // Legacy sessions without a recorded boot boundary are excluded from work-hour
  // totals: their duration may include overnight or pre-restart time.
  if (!bootAt) return null;
  const startMs = Math.max(recordedStart.getTime(), bootAt.getTime());
  const end = asDate(session.endAt) || asDate(session.lastHeartbeatAt) ||
    (Number(session.durationSeconds || 0) > 0
      ? new Date(recordedStart.getTime() + Number(session.durationSeconds) * 1000)
      : null);
  if (!end || end.getTime() <= startMs) return null;
  return { start: startMs, end: end.getTime() };
};
const mergeSessionRanges = (ranges: SessionRange[]) => {
  const sorted = ranges.filter(r => r.end > r.start).sort((a, b) => a.start - b.start);
  const merged: SessionRange[] = [];
  sorted.forEach(range => {
    const last = merged[merged.length - 1];
    if (last && range.start <= last.end) last.end = Math.max(last.end, range.end);
    else merged.push({ ...range });
  });
  return merged;
};
const mergedSessionDuration = (items: WorkSession[]) =>
  mergeSessionRanges(items.map(sessionRange).filter((r): r is SessionRange => !!r))
    .reduce((sum, range) => sum + Math.floor((range.end - range.start) / 1000), 0);
const mergedSessionRows = (items: WorkSession[]) => {
  const groups = new Map<string, WorkSession[]>();
  items.forEach(item => {
    const key = [item.uid, item.computerName || '', item.location || ''].join('|');
    groups.set(key, [...(groups.get(key) || []), item]);
  });
  return Array.from(groups.entries()).flatMap(([key, group]) => {
    const entries = group.map(session => ({ session, range: sessionRange(session) }))
      .filter((entry): entry is { session: WorkSession; range: SessionRange } => !!entry.range)
      .sort((a, b) => a.range.start - b.range.start);
    const merged: Array<{ first: WorkSession; start: number; end: number; statuses: string[] }> = [];
    entries.forEach(({ session, range }) => {
      const last = merged[merged.length - 1];
      if (last && range.start <= last.end) {
        last.end = Math.max(last.end, range.end);
        last.statuses.push(session.status || '');
      } else {
        merged.push({ first: session, start: range.start, end: range.end, statuses: [session.status || ''] });
      }
    });
    return merged.map((entry, index) => ({
      key: key + '|' + entry.start + '|' + index,
      session: {
        ...entry.first,
        startAt: new Date(entry.start),
        endAt: new Date(entry.end),
        lastHeartbeatAt: new Date(entry.end),
        durationSeconds: Math.floor((entry.end - entry.start) / 1000),
        status: entry.statuses.includes('active') ? 'active' :
          (entry.statuses.includes('interrupted') ? 'interrupted' : entry.first.status)
      } as WorkSession
    }));
  }).sort((a, b) => (asDate(b.session.startAt)?.getTime() || 0) - (asDate(a.session.startAt)?.getTime() || 0));
};

export const DesktopMonitoringTab: React.FC = () => {
  const [devices, setDevices] = useState<Device[]>([]);
  const [events, setEvents] = useState<EventRow[]>([]);
  const [sessions, setSessions] = useState<WorkSession[]>([]);
  const [registrations, setRegistrations] = useState<Registration[]>([]);
  const [reviewing, setReviewing] = useState('');
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [lastRefresh, setLastRefresh] = useState<Date | null>(null);
  const [clockNow, setClockNow] = useState(Date.now());
  const [registrationSearch, setRegistrationSearch] = useState('');
  const [registrationFrom, setRegistrationFrom] = useState('');
  const [registrationTo, setRegistrationTo] = useState('');
  const [hoursSearch, setHoursSearch] = useState('');
  const [hoursFrom, setHoursFrom] = useState('');
  const [hoursTo, setHoursTo] = useState('');
  const [sessionSearch, setSessionSearch] = useState('');
  const [sessionLocation, setSessionLocation] = useState('all');
  const [sessionFrom, setSessionFrom] = useState('');
  const [sessionTo, setSessionTo] = useState('');
  const [deviceSearch, setDeviceSearch] = useState('');
  const [deviceStatus, setDeviceStatus] = useState('all');
  const [activitySearch, setActivitySearch] = useState('');
  const [activityState, setActivityState] = useState('all');
  const [activityFrom, setActivityFrom] = useState('');
  const [activityTo, setActivityTo] = useState('');

  useEffect(() => {
    const timer = window.setInterval(() => setClockNow(Date.now()), 30000);
    return () => window.clearInterval(timer);
  }, []);

  useEffect(() => {
    const activeDb = getActiveDb();
    if (!activeDb) {
      setError('Firebase database is not available in this session.');
      setLoading(false);
      return;
    }
    let devicesReady = false;
    let eventsReady = false;
    let registrationsReady = false;
    let sessionsReady = false;
    const finishLoading = () => {
      if (devicesReady && eventsReady && registrationsReady && sessionsReady) {
        setLoading(false);
        setLastRefresh(new Date());
      }
    };
    const stopRegistrations = onSnapshot(
      query(collection(activeDb, 'desktop_monitoring_registrations'), orderBy('createdAt', 'desc'), limit(100)),
      snapshot => {
        setRegistrations(snapshot.docs.map(item => ({ uid: item.id, ...(item.data() as Omit<Registration, 'uid'>) })));
        registrationsReady = true; finishLoading();
      },
      err => { setError(err.message || 'Unable to read desktop registrations.'); registrationsReady = true; finishLoading(); }
    );
    const stopDevices = onSnapshot(
      query(collection(activeDb, 'desktop_monitoring_devices'), orderBy('lastSeenAt', 'desc'), limit(200)),
      snapshot => {
        setDevices(snapshot.docs.map(item => ({ uid: item.id, ...(item.data() as Omit<Device, 'uid'>) })));
        devicesReady = true;
        setError('');
        finishLoading();
      },
      err => { setError(err.message || 'Unable to read desktop devices. Check Firestore rules.'); devicesReady = true; finishLoading(); }
    );
    const stopEvents = onSnapshot(
      query(collection(activeDb, 'desktop_monitoring_events'), orderBy('sampledAt', 'desc'), limit(300)),
      snapshot => {
        setEvents(snapshot.docs.map(item => item.data() as EventRow));
        eventsReady = true;
        setError('');
        finishLoading();
      },
      err => { setError(err.message || 'Unable to read desktop activity. Check Firestore rules.'); eventsReady = true; finishLoading(); }
    );
    const stopSessions = onSnapshot(
      query(collection(activeDb, 'desktop_monitoring_sessions'), orderBy('startAt', 'desc'), limit(1000)),
      snapshot => {
        setSessions(snapshot.docs.map(item => item.data() as WorkSession));
        sessionsReady = true;
        setError('');
        finishLoading();
      },
      err => { setError(err.message || 'Unable to read Windows work sessions. Check Firestore rules.'); sessionsReady = true; finishLoading(); }
    );
    return () => { stopDevices(); stopEvents(); stopRegistrations(); stopSessions(); };
  }, []);

  // Registration is the source of truth for the employee's name. Older agent
  // records sometimes populated employeeName with the Windows computer name.
  const employeeNamesByUid = useMemo(() => {
    const names = new Map<string, string>();
    registrations.forEach(r => {
      const name = (r.name || '').trim();
      if (name) names.set(r.uid, name);
    });
    return names;
  }, [registrations]);
  const employeeNameFor = (uid: string, fallback?: string, computerName?: string) => {
    const computer = (computerName || '').trim().toLowerCase();
    const registered = (employeeNamesByUid.get(uid) || '').trim();
    if (registered && registered.toLowerCase() !== computer) return registered;
    const candidate = (fallback || '').trim();
    if (candidate && candidate !== uid && !candidate.toLowerCase().startsWith('pc-') &&
        candidate.toLowerCase() !== computer) return candidate;
    return 'Employee name not recorded';
  };

  const activeDevices = useMemo(() => devices.filter(d => {
    const last = asDate(d.lastSeenAt);
    return d.status === 'online' && !!last && clockNow - last.getTime() < 3 * 60 * 1000;
  }).length, [devices, clockNow]);
  const isDeviceOnline = (d: Device) => {
    const last = asDate(d.lastSeenAt);
    return d.status === 'online' && !!last && clockNow - last.getTime() < 3 * 60 * 1000;
  };
  const agentVersionLabel = (version?: string) =>
    !version || version === '0' ? 'Unknown — update required' :
    version === '0.2.2' ? '0.2.2 — update available' : version;
  const reviewRegistration = async (uid: string, status: 'approved' | 'rejected') => {
    setReviewing(uid);
    try {
      const activeDb = getActiveDb();
      if (!activeDb) throw new Error('Firebase database is not available.');
      await updateDoc(doc(activeDb, 'desktop_monitoring_registrations', uid), { status, reviewedAt: serverTimestamp() });
    } catch (err: any) { setError(err?.message || 'Unable to update registration.'); }
    finally { setReviewing(''); }
  };
  const pendingRegistrations = registrations.filter(r => (r.status || '').toLowerCase() === 'pending');
  const filteredRegistrations = pendingRegistrations.filter(r =>
    matchesText(`${r.name || ''} ${r.mobile || ''} ${r.computerName || ''}`, registrationSearch) &&
    matchesDateRange(r.createdAt, registrationFrom, registrationTo));
  const activeSamples = events.filter(e => e.state === 'active').length;
  const idleSamples = events.filter(e => e.state === 'idle').length;
  const deduplicatedSessions = useMemo(() => mergedSessionRows(sessions), [sessions]);
  const filteredSessionRows = deduplicatedSessions.filter(({ session }) =>
    sessionRange(session) !== null &&
    matchesText(`${employeeNameFor(session.uid, session.employeeName, session.computerName)} ${session.employeeCode || ''} ${session.computerName || ''}`, sessionSearch) &&
    (sessionLocation === 'all' || session.location === sessionLocation) &&
    matchesDateRange(session.startAt, sessionFrom, sessionTo));
  const filteredEvents = events.filter(e =>
    matchesText(`${employeeNameFor(e.uid, e.employeeCode, e.computerName)} ${e.computerName || ''} ${e.foregroundProcess || ''}`, activitySearch) &&
    (activityState === 'all' || e.state === activityState) &&
    matchesDateRange(e.sampledAt, activityFrom, activityTo));
  const filteredDevices = devices.filter(d =>
    matchesText(`${employeeNameFor(d.uid, d.employeeName, d.computerName)} ${d.employeeCode || ''} ${d.computerName || ''}`, deviceSearch) &&
    (deviceStatus === 'all' || (deviceStatus === 'online' ? isDeviceOnline(d) : !isDeviceOnline(d))));
  const employeeSessionTotals = useMemo(() => {
    const byEmployee = new Map<string, WorkSession[]>();
    sessions.filter(session => matchesDateRange(session.startAt, hoursFrom, hoursTo))
      .forEach(session => byEmployee.set(session.uid, [...(byEmployee.get(session.uid) || []), session]));
    return Array.from(byEmployee.entries()).map(([uid, items]) => {
      const first = items[0];
      return {
        uid,
        employeeCode: first.employeeCode || uid,
        employeeName: employeeNameFor(uid, first.employeeName, first.computerName),
        computerName: first.computerName || '',
        office: mergedSessionDuration(items.filter(item => item.location === 'office')),
        wfh: mergedSessionDuration(items.filter(item => item.location === 'work_from_home')),
        total: mergedSessionDuration(items),
        sessionCount: mergeSessionRanges(items.map(sessionRange).filter((r): r is SessionRange => !!r)).length
      };
    }).filter(row => matchesText(`${row.employeeName} ${row.employeeCode} ${row.computerName}`, hoursSearch))
      .sort((a, b) => a.employeeName.localeCompare(b.employeeName));
  }, [sessions, employeeNamesByUid, hoursSearch, hoursFrom, hoursTo]);
  const formatDuration = (seconds: number) => {
    const totalMinutes = Math.floor(Math.max(0, seconds) / 60);
    const hours = Math.floor(totalMinutes / 60);
    const minutes = totalMinutes % 60;
    return `${hours}h ${minutes.toString().padStart(2, '0')}m`;
  };

  return (
    <div className="space-y-5">
      <div className="flex flex-wrap items-center justify-between gap-3">
        <div className="flex items-center gap-4">
          <img src={exfinLogo} alt="EXFIN — Expert in Finance" className="h-20 w-auto rounded-md bg-white object-contain p-1" />
          <div>
          <h2 className="text-xl font-bold text-white">EXFIN Windows Monitor</h2>
          <p className="text-sm text-purple-200/70">Employee registration approvals, device health and startup-to-shutdown work session reports.</p><p className="mt-1 text-xs text-amber-200/80">Windows Monitor v0.2.6 uses a per-user installation and automatic in-place updates. The first launch prepares its update folder; one-PC testing is still required before rollout.</p>
          </div>
        </div>
        <a href="https://github.com/qtx1356-lang/exfin-oms-enterprise-v5/releases/tag/windows-agent-v0.2.6"
          target="_blank" rel="noreferrer"
          className="inline-flex items-center gap-2 rounded-lg border border-cyan-400/30 bg-cyan-500/10 px-4 py-2 text-sm font-semibold text-cyan-200 hover:bg-cyan-500/20">
          <Download size={16}/> Download Windows Monitor v0.2.6
        </a>
      </div>

      <div className="grid grid-cols-1 gap-3 sm:grid-cols-3">
        <Card className="p-4 bg-[#250F4C] border border-purple-500/20">
          <div className="flex items-center gap-2 text-purple-200/70 text-xs"><Monitor size={15}/> Registered PCs</div>
          <div className="mt-2 text-2xl font-bold text-white">{devices.length}</div>
        </Card>
        <Card className="p-4 bg-[#250F4C] border border-purple-500/20">
          <div className="flex items-center gap-2 text-purple-200/70 text-xs"><Activity size={15}/> Recently online</div>
          <div className="mt-2 text-2xl font-bold text-emerald-300">{activeDevices}</div>
          <p className="text-[11px] text-purple-200/60">Seen within the last 3 minutes</p>
        </Card>
        <Card className="p-4 bg-[#250F4C] border border-purple-500/20">
          <div className="flex items-center gap-2 text-purple-200/70 text-xs"><Clock3 size={15}/> Recent active / idle samples</div>
          <div className="mt-2 text-2xl font-bold text-white">{activeSamples} / {idleSamples}</div>
          <p className="text-[11px] text-purple-200/60">Latest 300 activity records</p>
        </Card>
      </div>

      {error && <div className="rounded-lg border border-amber-400/30 bg-amber-400/10 p-3 text-sm text-amber-100"><AlertTriangle className="mr-2 inline" size={16}/>{error}</div>}
      <Card className="overflow-hidden bg-[#250F4C] border border-purple-500/20">
        <div className="flex items-center justify-between border-b border-purple-400/15 p-4">
          <div className="text-white font-semibold">Pending computer registrations</div>
          <span className="text-xs text-amber-200">{filteredRegistrations.length} shown / {pendingRegistrations.length} awaiting approval</span>
        </div>
        <div className="flex flex-wrap gap-2 border-b border-purple-400/10 p-3">
          <FilterInput value={registrationSearch} onChange={setRegistrationSearch} placeholder="Search employee, mobile or PC" />
          <FilterDate value={registrationFrom} onChange={setRegistrationFrom} label="From" />
          <FilterDate value={registrationTo} onChange={setRegistrationTo} label="To" />
        </div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[720px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Mobile</th><th className="p-3">Company computer</th><th className="p-3">Requested</th><th className="p-3">Decision</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {filteredRegistrations.map(r => <tr key={r.uid}>
                <td className="p-3 font-semibold">{r.name || '—'}</td><td className="p-3">{r.mobile || '—'}</td>
                <td className="p-3">{r.computerName || '—'}</td><td className="p-3">{formatTime(r.createdAt)}</td>
                <td className="p-3 whitespace-nowrap">
                  <button disabled={reviewing === r.uid} onClick={() => reviewRegistration(r.uid, 'approved')} className="mr-2 rounded-md bg-emerald-600 px-3 py-1.5 text-xs font-bold text-white disabled:opacity-50">{reviewing === r.uid ? 'Saving…' : 'Approve'}</button>
                  <button disabled={reviewing === r.uid} onClick={() => reviewRegistration(r.uid, 'rejected')} className="rounded-md bg-rose-600/80 px-3 py-1.5 text-xs font-bold text-white disabled:opacity-50">Reject</button>
                </td>
              </tr>)}
              {!loading && pendingRegistrations.length === 0 && <tr><td colSpan={5} className="p-6 text-center text-purple-200/60">No pending registrations.</td></tr>}
            </tbody>
          </table>
        </div>
      </Card>

      <Card className="overflow-hidden bg-[#250F4C] border border-purple-500/20">
        <div className="border-b border-purple-400/15 p-4 text-white font-semibold">Work hours by employee</div>
        <p className="px-4 pb-3 text-xs text-purple-200/60">Only sessions with a verified Windows boot timestamp are included. Older records without that boundary are excluded from totals because their hours may include overnight or pre-restart time. Idle time is included.</p>
        <div className="flex flex-wrap gap-2 border-b border-purple-400/10 p-3"><FilterInput value={hoursSearch} onChange={setHoursSearch} placeholder="Filter employee / computer" /><FilterDate value={hoursFrom} onChange={setHoursFrom} label="From" /><FilterDate value={hoursTo} onChange={setHoursTo} label="To" /></div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[760px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Office hours</th><th className="p-3">Work From Home</th><th className="p-3">Total work hours</th><th className="p-3">Sessions</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {employeeSessionTotals.map(row => {
                const count = row.sessionCount;
                return <tr key={row.uid}>
                  <td className="p-3"><div className="font-semibold">{employeeNameFor(row.uid, row.employeeName, row.computerName)}</div><div className="text-xs text-purple-200/60">{row.employeeCode} · {row.computerName || 'Computer name unavailable'}</div></td>
                  <td className="p-3">{formatDuration(row.office)}</td><td className="p-3">{formatDuration(row.wfh)}</td>
                  <td className="p-3 font-semibold text-emerald-300">{formatDuration(row.total)}</td><td className="p-3">{count}</td>
                </tr>;
              })}
              {!loading && employeeSessionTotals.length === 0 && <tr><td colSpan={5} className="p-6 text-center text-purple-200/60">Work-hour totals will appear after the first confirmed Windows session.</td></tr>}
            </tbody>
          </table>
        </div>
      </Card>
      <Card className="overflow-hidden bg-[#250F4C] border border-purple-500/20">
        <div className="border-b border-purple-400/15 p-4 text-white font-semibold">Recent work sessions</div>
        <div className="flex flex-wrap gap-2 border-b border-purple-400/10 p-3">
          <FilterInput value={sessionSearch} onChange={setSessionSearch} placeholder="Search employee or computer" />
          <select value={sessionLocation} onChange={e => setSessionLocation(e.target.value)} className="rounded-md border border-purple-400/20 bg-[#190A35] px-3 py-2 text-xs text-white"><option value="all">All locations</option><option value="office">Office</option><option value="work_from_home">Work From Home</option></select>
          <FilterDate value={sessionFrom} onChange={setSessionFrom} label="From" /><FilterDate value={sessionTo} onChange={setSessionTo} label="To" />
        </div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[900px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Location</th><th className="p-3">Started</th><th className="p-3">Ended / Last heartbeat</th><th className="p-3">Duration</th><th className="p-3">Status</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {filteredSessionRows.slice(0, 100).map(({ session, key }) => <tr key={key}>
                <td className="p-3"><div className="font-semibold">{employeeNameFor(session.uid, session.employeeName || session.employeeCode, session.computerName)}</div><div className="text-xs text-purple-200/60">{session.employeeCode || session.uid} · {session.computerName || 'Computer name unavailable'}</div></td>
                <td className="p-3">{session.location === 'office' ? 'Office' : session.location === 'work_from_home' ? 'Work From Home' : '—'}</td>
                <td className="p-3 whitespace-nowrap">{formatTime(session.startAt)}</td>
                <td className="p-3 whitespace-nowrap">{formatTime(session.endAt || session.lastHeartbeatAt)}</td>
                <td className="p-3">{formatDuration(Number(session.durationSeconds || 0))}</td>
                <td className="p-3">{session.status || '—'}</td>
              </tr>)}
              {!loading && sessions.length === 0 && <tr><td colSpan={6} className="p-6 text-center text-purple-200/60">No work sessions recorded yet.</td></tr>}
            </tbody>
          </table>
        </div>
      </Card>
      <Card className="overflow-hidden bg-[#250F4C] border border-purple-500/20">
        <div className="flex items-center justify-between border-b border-purple-400/15 p-4">
          <div className="flex items-center gap-2 text-white font-semibold"><ShieldCheck size={17} className="text-cyan-300"/> Employee computers</div>
          <span className="text-xs text-purple-200/60">{loading ? 'Loading…' : lastRefresh ? `Live • refreshed ${lastRefresh.toLocaleTimeString()}` : 'Waiting for agent data'}</span>
        </div>
        <div className="flex flex-wrap gap-2 border-b border-purple-400/10 p-3"><FilterInput value={deviceSearch} onChange={setDeviceSearch} placeholder="Search employee or computer" /><select value={deviceStatus} onChange={e => setDeviceStatus(e.target.value)} className="rounded-md border border-purple-400/20 bg-[#190A35] px-3 py-2 text-xs text-white"><option value="all">All statuses</option><option value="online">Online</option><option value="offline">Offline</option></select></div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[650px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Computer</th><th className="p-3">Agent</th><th className="p-3">Last seen</th><th className="p-3">Status</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {filteredDevices.map(d => <tr key={d.uid}>
                <td className="p-3"><div className="font-semibold">{employeeNameFor(d.uid, d.employeeName, d.computerName)}</div><div className="text-xs text-purple-200/60">{d.employeeCode || d.uid}</div></td>
                <td className="p-3">{d.computerName || '—'}</td><td className="p-3">{agentVersionLabel(d.agentVersion)}</td>
                <td className="p-3">{formatTime(d.lastSeenAt)}</td>
                <td className="p-3"><span className={`rounded-full px-2 py-1 text-xs ${isDeviceOnline(d) ? 'bg-emerald-400/15 text-emerald-300' : 'bg-slate-400/15 text-slate-300'}`}>{isDeviceOnline(d) ? 'online' : 'offline'}</span></td>
              </tr>)}
              {!loading && devices.length === 0 && <tr><td colSpan={5} className="p-8 text-center text-purple-200/60">No Windows agents have reported yet.</td></tr>}
            </tbody>
          </table>
        </div>
      </Card>

      <Card className="overflow-hidden bg-[#250F4C] border border-purple-500/20">
        <div className="border-b border-purple-400/15 p-4 text-white font-semibold">Recent activity samples</div>
        <div className="flex flex-wrap gap-2 border-b border-purple-400/10 p-3">
          <FilterInput value={activitySearch} onChange={setActivitySearch} placeholder="Search employee, PC or process" />
          <select value={activityState} onChange={e => setActivityState(e.target.value)} className="rounded-md border border-purple-400/20 bg-[#190A35] px-3 py-2 text-xs text-white"><option value="all">Active and idle</option><option value="active">Active</option><option value="idle">Idle</option></select>
          <FilterDate value={activityFrom} onChange={setActivityFrom} label="From" /><FilterDate value={activityTo} onChange={setActivityTo} label="To" />
        </div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[720px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Time</th><th className="p-3">Employee</th><th className="p-3">Computer</th><th className="p-3">State</th><th className="p-3">Foreground process</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {filteredEvents.map((e,i) => <tr key={`${e.uid}-${i}`}>
                <td className="p-3 whitespace-nowrap">{formatTime(e.sampledAt)}</td><td className="p-3"><div className="font-semibold">{employeeNameFor(e.uid, e.employeeCode, e.computerName)}</div><div className="text-xs text-purple-200/60">{e.employeeCode || e.uid}</div></td><td className="p-3">{e.computerName || '—'}</td>
                <td className="p-3"><span className={e.state === 'idle' ? 'text-amber-300' : 'text-emerald-300'}>{e.state || '—'}</span></td>
                <td className="p-3">{e.foregroundProcess || (e.state === 'idle' ? 'Idle' : 'Not captured')}</td>
              </tr>)}
              {!loading && events.length === 0 && <tr><td colSpan={5} className="p-8 text-center text-purple-200/60">Activity appears after an approved company computer starts monitoring.</td></tr>}
            </tbody>
          </table>
        </div>
      </Card>
      <p className="text-xs leading-relaxed text-purple-200/50">Privacy boundary: this agent records foreground application process names and active/idle state only. It does not capture screenshots, keystrokes, passwords, clipboard contents, browser page contents or window titles.</p>
    </div>
  );
};
