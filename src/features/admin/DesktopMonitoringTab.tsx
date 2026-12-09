import React, { useEffect, useMemo, useState } from 'react';
import { Activity, Clock3, Monitor, RefreshCw, ShieldCheck, Download, AlertTriangle } from 'lucide-react';
import { collection, doc, limit, onSnapshot, orderBy, query, serverTimestamp, updateDoc } from 'firebase/firestore';
import { getActiveDb } from '../../services/firebase/config';
import { Card } from '../../components/ui/Card';

type Device = {
  uid: string; employeeCode?: string; employeeName?: string; computerName?: string;
  agentVersion?: string; status?: string; lastSeenAt?: any;
};
type Registration = { uid: string; name?: string; mobile?: string; computerName?: string; status?: string; createdAt?: any };
type EventRow = {
  uid: string; employeeCode?: string; sampledAt?: any; state?: 'active' | 'idle';
  idleSeconds?: number; foregroundProcess?: string; computerName?: string;
};
const asDate = (value: any): Date | null => {
  if (!value) return null;
  if (typeof value.toDate === 'function') return value.toDate();
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? null : date;
};
const formatTime = (value: any) => {
  const date = asDate(value);
  return date ? date.toLocaleString() : '—';
};

export const DesktopMonitoringTab: React.FC = () => {
  const [devices, setDevices] = useState<Device[]>([]);
  const [events, setEvents] = useState<EventRow[]>([]);
  const [registrations, setRegistrations] = useState<Registration[]>([]);
  const [reviewing, setReviewing] = useState('');
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [lastRefresh, setLastRefresh] = useState<Date | null>(null);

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
    const finishLoading = () => {
      if (devicesReady && eventsReady && registrationsReady) {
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
    return () => { stopDevices(); stopEvents(); stopRegistrations(); };
  }, []);

  const activeDevices = useMemo(() => devices.filter(d => {
    const last = asDate(d.lastSeenAt);
    return d.status === 'online' && !!last && Date.now() - last.getTime() < 3 * 60 * 1000;
  }).length, [devices]);
  const isDeviceOnline = (d: Device) => { const last = asDate(d.lastSeenAt); return d.status === 'online' && !!last && Date.now() - last.getTime() < 3 * 60 * 1000; };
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
  const activeSamples = events.filter(e => e.state === 'active').length;
  const idleSamples = events.filter(e => e.state === 'idle').length;

  return (
    <div className="space-y-5">
      <div className="flex flex-wrap items-center justify-between gap-3">
        <div>
          <h2 className="text-xl font-bold text-white">EXFIN Windows Monitor</h2>
          <p className="text-sm text-purple-200/70">Employee registration approvals, device health and active/idle summaries.</p><p className="mt-1 text-xs text-amber-200/80">The Windows agent is in validation; a public installer is not published yet.</p>
        </div>
        <a href="https://github.com/qtx1356-lang/exfin-oms-enterprise-v5/actions/workflows/windows-monitor-agent.yml"
          target="_blank" rel="noreferrer"
          className="inline-flex items-center gap-2 rounded-lg border border-cyan-400/30 bg-cyan-500/10 px-4 py-2 text-sm font-semibold text-cyan-200 hover:bg-cyan-500/20">
          <Download size={16}/> View Windows agent build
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
          <span className="text-xs text-amber-200">{pendingRegistrations.length} awaiting approval</span>
        </div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[720px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Mobile</th><th className="p-3">Company computer</th><th className="p-3">Requested</th><th className="p-3">Decision</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {pendingRegistrations.map(r => <tr key={r.uid}>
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
        <div className="flex items-center justify-between border-b border-purple-400/15 p-4">
          <div className="flex items-center gap-2 text-white font-semibold"><ShieldCheck size={17} className="text-cyan-300"/> Employee computers</div>
          <span className="text-xs text-purple-200/60">{loading ? 'Loading…' : lastRefresh ? `Live • refreshed ${lastRefresh.toLocaleTimeString()}` : 'Waiting for agent data'}</span>
        </div>
        <div className="overflow-x-auto">
          <table className="w-full min-w-[650px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Employee</th><th className="p-3">Computer</th><th className="p-3">Agent</th><th className="p-3">Last seen</th><th className="p-3">Status</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {devices.map(d => <tr key={d.uid}>
                <td className="p-3"><div className="font-semibold">{d.employeeName || 'Employee'}</div><div className="text-xs text-purple-200/60">{d.employeeCode || d.uid}</div></td>
                <td className="p-3">{d.computerName || '—'}</td><td className="p-3">{d.agentVersion || '—'}</td>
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
        <div className="overflow-x-auto">
          <table className="w-full min-w-[720px] text-left text-sm">
            <thead className="bg-black/15 text-xs uppercase text-purple-200/60"><tr><th className="p-3">Time</th><th className="p-3">Employee</th><th className="p-3">Computer</th><th className="p-3">State</th><th className="p-3">Foreground process</th></tr></thead>
            <tbody className="divide-y divide-purple-400/10 text-purple-50">
              {events.map((e,i) => <tr key={`${e.uid}-${i}`}>
                <td className="p-3 whitespace-nowrap">{formatTime(e.sampledAt)}</td><td className="p-3">{e.employeeCode || e.uid}</td><td className="p-3">{e.computerName || '—'}</td>
                <td className="p-3"><span className={e.state === 'idle' ? 'text-amber-300' : 'text-emerald-300'}>{e.state || '—'}</span></td>
                <td className="p-3">{e.foregroundProcess || (e.state === 'idle' ? 'Idle' : '—')}</td>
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
