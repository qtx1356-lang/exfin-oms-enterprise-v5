import React from 'react';
import { useNavigate } from 'react-router-dom';
import { Capacitor } from '@capacitor/core';
import { ArrowRight, ShieldCheck, UserRound } from 'lucide-react';

/**
 * Entry screen for the standalone employee URL.
 * Native attendance monitoring is started by MainActivity before the WebView
 * renders this screen, so choosing a portal never gates or restarts geofencing.
 */
export const EmployeePortalChooser: React.FC = () => {
  const navigate = useNavigate();
  const isNativeApp = Capacitor.isNativePlatform();

  return (
    <main className="min-h-screen bg-[#071A2B] text-[#F8FAFC] flex items-center justify-center p-5">
      <section className="w-full max-w-md space-y-6">
        <div className="text-center space-y-2">
          <div className="mx-auto w-14 h-14 rounded-2xl bg-cyan-400/10 border border-cyan-300/25 flex items-center justify-center">
            <ShieldCheck className="w-7 h-7 text-cyan-300" />
          </div>
          <p className="text-xs font-bold tracking-[0.22em] uppercase text-cyan-300">EXFIN OMS</p>
          <h1 className="text-2xl font-black tracking-tight">Choose your portal</h1>
          <p className="text-sm text-slate-300">Select where you want to continue.</p>
        </div>

        <div className="grid gap-3">
          <button
            type="button"
            onClick={() => navigate('/employee/dashboard', { replace: true })}
            className="group w-full rounded-2xl border border-cyan-300/30 bg-[#0D2B40] hover:bg-[#123750] p-5 text-left transition-colors focus:outline-none focus:ring-2 focus:ring-cyan-300"
          >
            <span className="flex items-center gap-4">
              <span className="w-12 h-12 shrink-0 rounded-xl bg-cyan-300/10 flex items-center justify-center">
                <UserRound className="w-6 h-6 text-cyan-200" />
              </span>
              <span className="min-w-0 flex-1">
                <span className="block text-lg font-extrabold">Employee</span>
                <span className="block mt-1 text-xs text-slate-300">Open the employee panel</span>
              </span>
              <ArrowRight className="w-5 h-5 text-cyan-200 transition-transform group-hover:translate-x-1" />
            </span>
          </button>

          <button
            type="button"
            onClick={() => navigate('/admin-portal/dashboard')}
            className="group w-full rounded-2xl border border-emerald-300/30 bg-[#0D2B40] hover:bg-[#123750] p-5 text-left transition-colors focus:outline-none focus:ring-2 focus:ring-emerald-300"
          >
            <span className="flex items-center gap-4">
              <span className="w-12 h-12 shrink-0 rounded-xl bg-emerald-300/10 flex items-center justify-center">
                <ShieldCheck className="w-6 h-6 text-emerald-200" />
              </span>
              <span className="min-w-0 flex-1">
                <span className="block text-lg font-extrabold">Admin</span>
                <span className="block mt-1 text-xs text-slate-300">Open the admin panel</span>
              </span>
              <ArrowRight className="w-5 h-5 text-emerald-200 transition-transform group-hover:translate-x-1" />
            </span>
          </button>
        </div>

        {isNativeApp && (
          <p className="text-center text-xs leading-relaxed text-emerald-200/90">
            Automatic attendance monitoring continues in the background while you choose a portal.
          </p>
        )}
      </section>
    </main>
  );
};
