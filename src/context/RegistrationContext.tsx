// APPLICATION STARTUP MUST NEVER DEPEND ON NETWORK CONNECTIVITY. OFFLINE MUST BOOT THE NORMAL APPLICATION SHELL.
import React, { createContext, useContext, useEffect, useState } from 'react';
import { doc, getDoc, onSnapshot, runTransaction, setDoc, collection, query, where, getDocs, deleteDoc, updateDoc } from 'firebase/firestore';
import { signInAnonymously, onAuthStateChanged, User } from 'firebase/auth';
import { db, auth } from '../services/firebase/config';
import { Device } from '@capacitor/device';
import { Capacitor } from '@capacitor/core';
import { App } from '@capacitor/app';
import { logStartupTag } from '../services/startup/startupPerformanceLogger';
import {
  registerEmployeeDeviceToken,
  invalidateEmployeeDeviceToken,
} from '../services/notification/pushNotificationService';
import { clearNotificationStorageForUser, dispatchNotificationsUpdated } from '../services/notification/notificationStorage';
import { createAuditLog } from '../services/audit/auditService';
import { syncEmployeeIdentityToNative } from '../services/attendance/nativeGeofenceBridge';
import { initNativePushNotifications } from '../services/notification/nativePushNotificationService';

type RegistrationStatus = 'unregistered' | 'Pending Approval' | 'Approved' | 'Rejected' | 'loading' | 'mobile_recovery' | 'suspended_notice';

interface RegistrationContextType {
  status: RegistrationStatus;
  rejectionReason?: string;
  employeeData?: any;
  submitRegistration: (name: string, mobileNumber: string, selfieBase64: string) => Promise<void>;
  verifyMobileForRecovery: (mobileNumber: string) => Promise<boolean>;
  resetRegistration: () => void;
  resetEmployeePortalSession: () => void;
  authUser: User | null;
  recoveryMobileInput: string;
  setRecoveryMobileInput: (val: string) => void;
  recoveryError: string | null;
  recoveryLoading: boolean;
}

const RegistrationContext = createContext<RegistrationContextType | undefined>(undefined);

// Helper to normalize phone numbers
const normalizeMobile = (num: string): string => {
  if (!num) return '';
  const digits = num.replace(/\D/g, '');
  if (digits.length >= 10) {
    return digits.slice(-10); // Last 10 digits as canonical
  }
  return digits;
};

const isEmployeePortalPath = (): boolean =>
  typeof window !== 'undefined' && window.location.pathname.startsWith('/employee');

// Keep the public browser portal's saved employee identity separate from the
// native/PWA employee session on the same origin. This prevents a profile
// already cached by another app route from appearing in /employee.
const registrationStorageKey = (key: string): string =>
  isEmployeePortalPath() ? `employee_portal_${key}` : key;
const getRegistrationStorage = (key: string): string | null =>
  localStorage.getItem(registrationStorageKey(key));
const setRegistrationStorage = (key: string, value: string): void =>
  localStorage.setItem(registrationStorageKey(key), value);
const removeRegistrationStorage = (key: string): void =>
  localStorage.removeItem(registrationStorageKey(key));

const getTime = () => new Date().toISOString().substring(11, 23);

export const RegistrationProvider: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  React.useEffect(() => {
    console.log(`[FLICKER-TRACE] RegistrationProvider MOUNT ${getTime()}`);
    return () => console.log(`[FLICKER-TRACE] RegistrationProvider UNMOUNT ${getTime()}`);
  }, []);

  const [localRegId, setLocalRegId] = useState<string | null>(() => getRegistrationStorage('registrationId'));
  const [employeeData, setEmployeeData] = useState<any>(() => {
    try {
      const raw = getRegistrationStorage('cached_registration_data');
      return raw ? JSON.parse(raw) : null;
    } catch {
      return null;
    }
  });

  const setEmployeeDataIfChanged = React.useCallback((newData: any) => {
    setEmployeeData((prev: any) => {
      if (!prev) return newData;
      if (!newData) return null;
      if (
        prev.id === newData.id &&
        prev.employeeCode === newData.employeeCode &&
        prev.status === newData.status &&
        prev.role === newData.role &&
        prev.name === newData.name &&
        prev.office === newData.office &&
        prev.townCity === newData.townCity &&
        prev.designation === newData.designation &&
        prev.phone === newData.phone &&
        prev.mobileNumber === newData.mobileNumber
      ) {
        return prev;
      }
      return { ...prev, ...newData };
    });
  }, []);
  const [status, setStatus] = useState<RegistrationStatus>(() => {
    const savedRegId = getRegistrationStorage('registrationId');
    if (!savedRegId) return 'mobile_recovery';
    try {
      const raw = getRegistrationStorage('cached_registration_data');
      if (raw) {
        const parsed = JSON.parse(raw);
        if (parsed.status === 'Suspended' || parsed.status === 'Blocked' || parsed.status === 'INACTIVE') {
          return 'suspended_notice';
        }
        if (parsed.status === 'Rejected') return 'Rejected';
        if (parsed.status === 'Pending Approval') return 'Pending Approval';
        return parsed.status || 'Approved';
      }
    } catch {}
    return 'Approved';
  });
  const [rejectionReason, setRejectionReason] = useState<string>();
  const [authUser, setAuthUser] = useState<User | null>(null);

  const [recoveryMobileInput, setRecoveryMobileInput] = useState<string>('');
  const [recoveryError, setRecoveryError] = useState<string | null>(null);
  const [recoveryLoading, setRecoveryLoading] = useState<boolean>(false);

  useEffect(() => {
    if (!auth) return;
    const unsubAuth = onAuthStateChanged(auth, (user) => {
      setAuthUser(user);
    });
    return () => unsubAuth();
  }, []);

  // Register the real FCM device token after the employee's authenticated session is approved.
  // This is separate from Firestore notification records and does not change attendance monitoring.
  useEffect(() => {
    // Always obtain/cache the Android FCM token for an authenticated native session.
    // The server endpoint independently verifies employee approval before storing it.
    // This avoids silently skipping token acquisition while registration status is still
    // loading or uses legacy values such as "Approved " / a recovery status.
    if (!authUser?.uid) return;

    // Legacy registration records may store the employee code in employeeId or id,
    // and the registration document ID is a final fallback. The token API needs a
    // canonical employee identity when Firebase Auth has issued a new/anonymous UID.
    let cachedRegistration: any = null;
    try {
      const raw = getRegistrationStorage('cached_registration_data');
      cachedRegistration = raw ? JSON.parse(raw) : null;
    } catch {
      cachedRegistration = null;
    }
    const employeeCode = String(
      employeeData?.employeeCode
      || employeeData?.employeeId
      || employeeData?.id
      || cachedRegistration?.employeeCode
      || cachedRegistration?.employeeId
      || cachedRegistration?.id
      || localRegId
      || getRegistrationStorage('registrationId')
      || ''
    ).trim();

    void initNativePushNotifications({
      userId: authUser.uid,
      uid: authUser.uid,
      employeeCode,
      role: 'EMPLOYEE',
    });
  }, [
    authUser?.uid,
    status,
    employeeData?.employeeCode,
    employeeData?.employeeId,
    employeeData?.id,
    employeeData?.status,
    localRegId,
  ]);

  // Native Android app heartbeat: report installation presence while the app is running.
  // Android does not send an uninstall callback, so the admin UI interprets stale heartbeats
  // as inactivity / possible uninstall rather than claiming a definite uninstall.
  useEffect(() => {
    if (!Capacitor.isNativePlatform() || Capacitor.getPlatform() !== 'android') return;
    if (!localRegId || !(status === 'Approved' || employeeData?.status === 'Approved')) return;

    const activeDb = db.concrete || db;
    if (!activeDb) return;

    let disposed = false;
    let appStateListener: { remove: () => Promise<void> } | null = null;

    const sendHeartbeat = async () => {
      if (disposed) return;
      try {
        await updateDoc(doc(activeDb, 'registrations', localRegId), {
          appInstallStatus: 'INSTALLED',
          appPlatform: 'android',
          appPackageName: 'com.exfin.oms',
          lastAppHeartbeatAt: new Date().toISOString(),
        });
      } catch (error) {
        // A missed heartbeat is not evidence of uninstall; the device may be offline.
        console.warn('[AppPresence] Could not send native app heartbeat:', error);
      }
    };

    void sendHeartbeat();
    const intervalId = window.setInterval(() => {
      if (typeof document === 'undefined' || document.visibilityState === 'visible') {
        void sendHeartbeat();
      }
    }, 5 * 60 * 1000);

    void App.addListener('appStateChange', ({ isActive }) => {
      if (isActive) void sendHeartbeat();
    }).then((listener) => {
      if (disposed) void listener.remove();
      else appStateListener = listener;
    }).catch((error) => {
      console.warn('[AppPresence] Could not subscribe to app foreground events:', error);
    });

    return () => {
      disposed = true;
      window.clearInterval(intervalId);
      if (appStateListener) void appStateListener.remove();
    };
  }, [localRegId, status, employeeData?.status]);

  // Keep Native Geofence Employee Identity synchronized whenever employeeData is present and approved
  useEffect(() => {
    if (employeeData && (status === 'Approved' || employeeData.status === 'Approved')) {
      const empId = employeeData.employeeCode || employeeData.id || employeeData.uid;
      const empName = employeeData.name || employeeData.fullName || 'Employee';
      const townCity = employeeData.townCity || 'Raniganj HQ';
      if (empId) {
        syncEmployeeIdentityToNative({
          id: empId,
          name: empName,
          townCity
        }).catch(() => {});
      }
    }
  }, [employeeData, status]);

  // ROOT-CAUSE IDENTITY FLOW FIX: Auto-link authenticated user (Admin/TL) to Employee Registration
  useEffect(() => {
    let isMounted = true;
    const activeDb = db.concrete || db;
    
    // The standalone employee portal is a shared public URL. Never auto-assign
    // an employee profile there from a browser's Firebase session (including an
    // email fallback). A fresh portal session must use the explicit mobile
    // recovery/registration flow so one employee cannot inherit another profile.
    const isStandaloneEmployeePortal = isEmployeePortalPath();

    if (!isStandaloneEmployeePortal && authUser && status === 'mobile_recovery' && !localRegId && activeDb && navigator.onLine) {
      const autoLink = async () => {
        try {
          console.log(`[REGISTRATION_AUTO_LINK] Attempting to link authenticated user: ${authUser.uid}`);
          const regsRef = collection(activeDb, 'registrations');
          
          // 1. Try UID mapping
          const qUid = query(regsRef, where('uid', '==', authUser.uid));
          const snapUid = await getDocs(qUid);
          
          let foundDoc = null;
          if (!snapUid.empty) {
            foundDoc = snapUid.docs[0];
          } else if (authUser.email) {
            // 2. Try Email mapping fallback
            const qEmail = query(regsRef, where('email', '==', authUser.email));
            const snapEmail = await getDocs(qEmail);
            if (!snapEmail.empty) {
              foundDoc = snapEmail.docs[0];
            }
          }

          if (foundDoc && isMounted) {
            const data = foundDoc.data();
            const regId = foundDoc.id;
            console.log(`[REGISTRATION_AUTO_LINK] Success! Linked to: ${data.name} (${regId})`);
            
            setRegistrationStorage('registrationId', regId);
            setRegistrationStorage('cached_registration_data', JSON.stringify({ ...data, id: regId }));
            
            setLocalRegId(regId);
            setEmployeeDataIfChanged(data);
            const regStatus = data.status || 'Approved';
            if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
              setStatus('suspended_notice');
              setRejectionReason(data.rejectionReason || `Account status is ${regStatus}.`);
            } else if (regStatus === 'Rejected') {
              setStatus('Rejected');
            } else if (regStatus === 'Pending Approval') {
              setStatus('Pending Approval');
            } else {
              setStatus('Approved');
            }
          }
        } catch (err) {
          console.warn('[REGISTRATION_AUTO_LINK] Error:', err);
        }
      };
      
      autoLink();
    }
    
    return () => { isMounted = false; };
  }, [authUser, status, localRegId]);

  const getOrGenerateSyncDeviceId = (): string => {
    let dId = localStorage.getItem('deviceId') || '';
    if (!dId || dId === 'default' || dId === 'unknown' || dId === 'device' || dId === 'EXFIN_DEVICE') {
      dId = 'dev_' + Math.random().toString(36).substring(2, 15) + '_' + Math.random().toString(36).substring(2, 15) + '_' + Date.now().toString(36);
      localStorage.setItem('deviceId', dId);
    }
    return dId;
  };

  const getDeviceInfo = async () => {
    let deviceId = localStorage.getItem('deviceId') || '';
    
    if (!deviceId || deviceId === 'default' || deviceId === 'unknown' || deviceId === 'device' || deviceId === 'EXFIN_DEVICE') {
      try {
        const deviceIdInfo = await Device.getId();
        if (deviceIdInfo && deviceIdInfo.identifier && 
            deviceIdInfo.identifier !== 'default' && 
            deviceIdInfo.identifier !== 'unknown' && 
            deviceIdInfo.identifier !== 'localhost' &&
            deviceIdInfo.identifier !== 'device' &&
            deviceIdInfo.identifier !== 'EXFIN_DEVICE' &&
            deviceIdInfo.identifier.length > 4) {
          deviceId = deviceIdInfo.identifier;
        }
      } catch (e) {
        console.warn('Device.getId() failed, checking localStorage fallback:', e);
      }
    }

    if (!deviceId || deviceId === 'default' || deviceId === 'unknown' || deviceId === 'device' || deviceId === 'EXFIN_DEVICE') {
      deviceId = getOrGenerateSyncDeviceId();
    } else {
      localStorage.setItem('deviceId', deviceId);
    }
    
    const ua = navigator.userAgent;
    let deviceModel = 'Web Browser';
    let androidVersion = 'N/A';
    
    try {
      const info = await Device.getInfo();
      deviceModel = info.model;
      androidVersion = info.osVersion;
    } catch (e) {
      if (/android/i.test(ua)) {
        const match = ua.match(/Android\s([0-9\.]*)/);
        androidVersion = match ? match[1] : 'Unknown';
        
        const modelMatch = ua.match(/Android.*; (.*) Build/);
        deviceModel = modelMatch ? modelMatch[1] : 'Android Device';
      } else if (/iPhone|iPad|iPod/i.test(ua)) {
        deviceModel = 'iOS Device';
      }
    }
    
    logStartupTag('DEVICE_ID_READY', `Device ID: ${deviceId}, Model: ${deviceModel}`);
    return { deviceId, deviceModel, androidVersion, appVersion: 'v5.1.0' };
  };

  useEffect(() => {
    let isMounted = true;
    let unsubSnapshot: (() => void) | null = null;

    const initializeRegistration = async () => {
      const activeDb = db.concrete || db;
      logStartupTag('REGISTRATION_CHECK_START', 'Checking registration via local session / mobile recovery');

      if (!activeDb) {
        if (isMounted) setStatus('unregistered');
        return;
      }

      try {
        const savedRegId = getRegistrationStorage('registrationId');
        
        if (savedRegId) {
          // Pre-populate with locally cached registration data if available
          const cachedDataRaw = getRegistrationStorage('cached_registration_data');
          if (cachedDataRaw) {
            try {
              const cachedData = JSON.parse(cachedDataRaw);
              if (cachedData && isMounted) {
                setLocalRegId(savedRegId);
                setEmployeeDataIfChanged(cachedData);
                const regStatus = cachedData.status || 'Approved';
                if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
                  setStatus('suspended_notice');
                  setRejectionReason(cachedData.rejectionReason || `Account status is ${regStatus}.`);
                } else if (regStatus === 'Rejected') {
                  setStatus('Rejected');
                } else if (regStatus === 'Pending Approval') {
                  setStatus('Pending Approval');
                } else {
                  setStatus('Approved');
                }
              }
            } catch (e) {
              console.warn('Failed to parse cached_registration_data:', e);
            }
          } else if (isMounted) {
            setLocalRegId(savedRegId);
            setStatus('Approved');
          }

          // If offline, preserve the local cached session without throwing network errors
          if (!navigator.onLine) {
            return;
          }

          const { deviceId } = await getDeviceInfo();

          // Verify saved registration with Firestore
          try {
            const regDocRef = doc(activeDb, 'registrations', savedRegId);
            const regSnap = await getDoc(regDocRef);
            if (regSnap.exists()) {
              const data = regSnap.data();
              const regStatus = data.status || 'Pending Approval';
              
              // Cache latest data
              try {
                setRegistrationStorage('cached_registration_data', JSON.stringify({ ...data, id: savedRegId }));
              } catch (e) {}

              // Check status restrictions
              if (regStatus === 'Rejected') {
                if (isMounted) {
                  setStatus('Rejected');
                  setEmployeeDataIfChanged(data);
                }
                return;
              }

              if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
                if (isMounted) {
                  setStatus('suspended_notice');
                  setRejectionReason(data.rejectionReason || `Account status is ${regStatus}. Please contact your administrator.`);
                  setEmployeeDataIfChanged(data);
                }
                return;
              }

              // Update deviceId association on session startup for tracking (Mobile = Identity, Device = Info)
              if (data.deviceId !== deviceId) {
                await updateDoc(regDocRef, { deviceId, deviceModel: (await getDeviceInfo()).deviceModel, lastSyncTime: new Date().toISOString() });
              }

              if (isMounted) {
                setLocalRegId(savedRegId);
                setEmployeeDataIfChanged(data);
                setStatus(regStatus === 'Approved' ? 'Approved' : regStatus);
              }

              // Realtime listener (only when online)
              if (isMounted && typeof navigator !== 'undefined' && navigator.onLine) {
                const unsub = onSnapshot(regDocRef, (docSnap) => {
                  if (!isMounted) {
                    unsub();
                    return;
                  }
                  if (docSnap.exists()) {
                    const liveData = docSnap.data();
                    const liveStatus = liveData.status || 'Pending Approval';
                    try {
                      setRegistrationStorage('cached_registration_data', JSON.stringify({ ...liveData, id: savedRegId }));
                    } catch (e) {}
                    if (liveStatus === 'Suspended' || liveStatus === 'Blocked' || liveStatus === 'INACTIVE' || liveStatus === 'Rejected') {
                      setStatus('suspended_notice');
                      setRejectionReason(liveData.rejectionReason || `Account status is ${liveStatus}.`);
                    } else {
                      setStatus(liveStatus === 'Approved' ? 'Approved' : liveStatus);
                    }
                    setEmployeeDataIfChanged(liveData);
                  } else {
                    removeRegistrationStorage('registrationId');
                    removeRegistrationStorage('cached_registration_data');
                    setLocalRegId(null);
                    setEmployeeData(null);
                    setStatus('unregistered');
                  }
                }, (error) => {
                  console.warn('Realtime registration snapshot error (retaining local state):', error);
                });
                unsubSnapshot = unsub;
              }
              return;
            } else {
              // Doc explicitly does not exist on server
              if (navigator.onLine) {
                removeRegistrationStorage('registrationId');
                removeRegistrationStorage('cached_registration_data');
                if (isMounted) {
                  setLocalRegId(null);
                  setEmployeeData(null);
                  setStatus('mobile_recovery');
                }
                return;
              }
            }
          } catch (netErr) {
            console.warn('Firestore registration check failed (retaining cached session):', netErr);
            if (isMounted) {
              setLocalRegId(savedRegId);
              if (cachedDataRaw) {
                try {
                  const cachedData = JSON.parse(cachedDataRaw);
                  const regStatus = cachedData.status || 'Approved';
                  if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
                    setStatus('suspended_notice');
                  } else if (regStatus === 'Rejected') {
                    setStatus('Rejected');
                  } else if (regStatus === 'Pending Approval') {
                    setStatus('Pending Approval');
                  } else {
                    setStatus('Approved');
                  }
                } catch (e) {
                  setStatus('Approved');
                }
              } else {
                setStatus('Approved');
              }
            }
            return;
          }
        } else {
          // No saved registration ID -> Prompt "Welcome Back" mobile number recovery
          if (isMounted) {
            setStatus('mobile_recovery');
          }
        }

      } catch (err: any) {
        console.error('Registration init error:', err);
        // Fallback for offline / network timeout: preserve local session if registration ID exists
        const savedRegId = getRegistrationStorage('registrationId');
        if (savedRegId && isMounted) {
          setLocalRegId(savedRegId);
          const cachedDataRaw = getRegistrationStorage('cached_registration_data');
          if (cachedDataRaw) {
            try {
              const cachedData = JSON.parse(cachedDataRaw);
              setEmployeeDataIfChanged(cachedData);
              const regStatus = cachedData.status || 'Approved';
              if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
                setStatus('suspended_notice');
              } else if (regStatus === 'Rejected') {
                setStatus('Rejected');
              } else if (regStatus === 'Pending Approval') {
                setStatus('Pending Approval');
              } else {
                setStatus('Approved');
              }
              return;
            } catch (e) {}
          }
          setStatus('Approved');
          return;
        }
        if (isMounted) setStatus('mobile_recovery');
      }
    };

    initializeRegistration();

    return () => {
      isMounted = false;
      if (unsubSnapshot) unsubSnapshot();
    };
  }, []);

  // Verify mobile number for reinstall recovery
  const verifyMobileForRecovery = async (mobile: string): Promise<boolean> => {
    const activeDb = db.concrete || db;
    if (!activeDb) return false;
    const canonical = normalizeMobile(mobile);
    
    const maskedMobile = canonical.length >= 4 ? `******${canonical.slice(-4)}` : '******';
    console.log(`[Verification] Start for registered mobile ending ${maskedMobile.slice(-4)}`);

    if (!canonical || canonical.length < 10) {
      setRecoveryError('Please enter a valid 10-digit mobile number.');
      return false;
    }

    setRecoveryLoading(true);
    setRecoveryError(null);

    let timeoutId: ReturnType<typeof setTimeout> | undefined;
    const timeoutPromise = new Promise<never>((_, reject) => {
      timeoutId = setTimeout(() => reject(new Error('Account verification is taking too long. Check your connection and try again.')), 30000);
    });

    // Firestore can temporarily throttle reads during bursts or when the network
    // reconnects. Retry only transient capacity/network errors, with backoff.
    const readWithBackoff = async (makeRead: () => Promise<any>) => {
      const retryable = (error: any) => {
        const code = String(error?.code || '').toLowerCase();
        const message = String(error?.message || '').toLowerCase();
        return code.includes('resource-exhausted') ||
          code.includes('unavailable') ||
          code.includes('deadline-exceeded') ||
          code.includes('aborted') ||
          message.includes('throttl') ||
          message.includes('rate limit') ||
          message.includes('temporarily unavailable');
      };

      let lastError: any;
      for (let attempt = 0; attempt < 4; attempt++) {
        try {
          return await Promise.race([makeRead(), timeoutPromise]);
        } catch (error: any) {
          lastError = error;
          if (attempt === 3 || !retryable(error)) throw error;
          await new Promise((resolve) => setTimeout(resolve, 700 * (2 ** attempt)));
        }
      }
      throw lastError;
    };

    try {
      const regsRef = collection(activeDb, 'registrations');

      // Step 1: Optimized query by canonicalMobile
      const q = query(regsRef, where('canonicalMobile', '==', canonical));

      console.log('[Verification] Looking up registered mobile in Firestore.');
      const snap = await readWithBackoff(() => getDocs(q)) as any;
      
      let matchedReg: { id: string; data: any } | null = null;
      
      if (!snap.empty) {
        matchedReg = { id: snap.docs[0].id, data: snap.docs[0].data() };
        console.log(`[Verification] Match found via canonicalMobile: ${snap.docs[0].id}`);
      } else {
        // Step 2: Fallback query by raw mobileNumber
        console.log('[Verification] No canonical match; checking legacy mobileNumber field.');
        const q2 = query(regsRef, where('mobileNumber', '==', mobile));
        const snap2 = await readWithBackoff(() => getDocs(q2)) as any;
        if (!snap2.empty) {
          matchedReg = { id: snap2.docs[0].id, data: snap2.docs[0].data() };
          console.log(`[Verification] Match found via raw mobileNumber: ${snap2.docs[0].id}`);
        }
      }

      if (!matchedReg) {
        console.log(`[Verification] No employee match for registered mobile ending ${maskedMobile.slice(-4)}.`);
        setStatus('unregistered');
        return false;
      }

      const { id: regId, data: regData } = matchedReg as { id: string; data: any };
      const regStatus = regData.status || 'Pending Approval';

      console.log(`[Verification] Existing employee found: ${regData.name}, Status: ${regStatus}`);

      // Check if completely deleted
      if (regData.isDeleted || regStatus === 'Deleted') {
        setRecoveryError('This account was completely deleted. Please register as a new employee.');
        setStatus('unregistered');
        return false;
      }

      // Check Status
      if (regStatus === 'Rejected') {
        setStatus('Rejected');
        setEmployeeData(regData);
        return false;
      }

      if (regStatus === 'Suspended' || regStatus === 'Blocked' || regStatus === 'INACTIVE') {
        setStatus('suspended_notice');
        setRejectionReason(regData.rejectionReason || `Your account is currently ${regStatus}. Please contact your administrator.`);
        setEmployeeData(regData);
        return false;
      }

      if (regStatus === 'Pending Approval') {
        setRegistrationStorage('registrationId', regId);
        setLocalRegId(regId);
        setEmployeeData(regData);
        setStatus('Pending Approval');
        return true;
      }

      // APPROVED RECOVERY SUCCESS!
      const { deviceId, deviceModel } = await getDeviceInfo();
      const regDocRef = doc(activeDb, 'registrations', regId);
      
      console.log(`[Verification] Restoring account for ${regData.name} on device ${deviceId}`);

      // Update session and device association
      await Promise.race([
        updateDoc(regDocRef, {
          deviceId,
          deviceModel,
          lastSyncTime: new Date().toISOString(),
          lastRestoredAt: new Date().toISOString()
        }),
        timeoutPromise
      ]);

      setRegistrationStorage('registrationId', regId);
      try {
        setRegistrationStorage('cached_registration_data', JSON.stringify({ ...regData, deviceId }));
      } catch (e) {}

      setLocalRegId(regId);
      setEmployeeData({ ...regData, deviceId });
      setStatus('Approved');

      // Audit Log
      try {
        const maskedMobile = canonical.length >= 10 ? `******${canonical.slice(-4)}` : '******';
        await createAuditLog({
          action: 'ACCOUNT_RESTORED',
          actionCategory: 'Authentication',
          performedByUserId: regId,
          performedByName: regData.name || 'Employee',
          performedByRole: 'EMPLOYEE',
          employeeCode: regData.employeeCode || regId,
          targetUserId: regId,
          targetUserName: regData.name || 'Employee',
          targetRecordId: regId,
          description: `Account successfully restored via mobile number recovery (${maskedMobile})`,
          result: 'SUCCESS',
          source: 'EMPLOYEE_APP',
          metadata: { deviceModel }
        });
      } catch (auditErr) {
        console.warn('Audit log creation failed:', auditErr);
      }

      return true;

    } catch (err: any) {
      console.error('[Verification] Account recovery lookup failed:', err?.code || err?.message || err);
      const code = String(err?.code || '').toLowerCase();
      const message = String(err?.message || '').toLowerCase();
      if (code.includes('resource-exhausted') || message.includes('throttl') || message.includes('rate limit')) {
        setRecoveryError('The verification service is temporarily busy. Please wait 30 seconds and try again. Your account has not been changed.');
      } else if (code.includes('unavailable') || code.includes('deadline-exceeded') || !navigator.onLine) {
        setRecoveryError('Unable to reach the account verification service. Check your internet connection and try again.');
      } else {
        setRecoveryError(err.message || 'Unable to verify your registered mobile number. Please try again.');
      }
      return false;
    } finally {
      if (timeoutId) clearTimeout(timeoutId);
      setRecoveryLoading(false);
    }
  };

  const submitRegistration = async (name: string, mobileNumber: string, selfieBase64: string) => {
    const activeDb = db.concrete || db;
    const activeAuth = auth.concrete || auth;
    if (!activeDb) throw new Error('Firestore not initialized');
    
    console.log(`[Registration] Submitting for ${name} (${mobileNumber})`);
    
    let currentAuthUser = activeAuth?.currentUser || null;
    if (!currentAuthUser && activeAuth) {
      try {
        const credential = await signInAnonymously(activeAuth);
        currentAuthUser = credential.user;
      } catch (authErr: any) {
        console.warn('[Registration] Anonymous auth failed:', authErr);
      }
    }

    const { deviceId, deviceModel, androidVersion, appVersion } = await getDeviceInfo();
    const canonical = normalizeMobile(mobileNumber);
    
    const timeoutPromise = new Promise((_, reject) => 
      setTimeout(() => reject(new Error('Registration timed out. Please check your connection.')), 20000)
    );

    try {
      // Check if mobile number already exists across registrations
      const regsRef = collection(activeDb, 'registrations');
      const q = query(regsRef, where('canonicalMobile', '==', canonical));
      const snap = await Promise.race([getDocs(q), timeoutPromise]) as any;
      
      let existingReg: { id: string; data: any } | null = null;

      if (!snap.empty) {
        existingReg = { id: snap.docs[0].id, data: snap.docs[0].data() };
        console.log(`[Registration] Mobile found: ${existingReg.id}`);
      } else {
        // Fallback check
        const q2 = query(regsRef, where('mobileNumber', '==', mobileNumber));
        const snap2 = await Promise.race([getDocs(q2), timeoutPromise]) as any;
        if (!snap2.empty) {
          existingReg = { id: snap2.docs[0].id, data: snap2.docs[0].data() };
          console.log(`[Registration] Mobile found (raw): ${existingReg.id}`);
        }
      }

      let registrationId = '';
      let existingData: any = null;
      let finalEmployeeCode = '';

      if (existingReg) {
        registrationId = (existingReg as any).id;
        existingData = (existingReg as any).data;
        finalEmployeeCode = existingData.employeeCode || registrationId;
        console.log(`[Registration] Using existing ID: ${registrationId}`);
      } else {
        // DO NOT use deviceId for identity restoration as per user request
        // Only use mobile number (handled above)
        console.log(`[Registration] Creating new employee record`);
        const counterRef = doc(activeDb, 'metadata', 'counters');
        finalEmployeeCode = await Promise.race([
          runTransaction(activeDb, async (transaction) => {
            const counterDoc = await transaction.get(counterRef);
            let newSeq = 1;
            if (counterDoc.exists() && counterDoc.data().employeeCodeSequence) {
              newSeq = counterDoc.data().employeeCodeSequence + 1;
            }
            transaction.set(counterRef, { employeeCodeSequence: newSeq }, { merge: true });
            return `EXFRNG${newSeq.toString().padStart(3, '0')}`;
          }),
          timeoutPromise
        ]) as string;
        registrationId = currentAuthUser?.uid || finalEmployeeCode;
      }

      const registrationData = {
        employeeCode: finalEmployeeCode,
        name,
        mobileNumber,
        canonicalMobile: canonical,
        deviceId,
        deviceModel,
        androidVersion,
        appVersion,
        selfieUrl: selfieBase64,
        registrationDate: existingData?.registrationDate || new Date().toISOString(),
        lastUpdated: new Date().toISOString(),
        status: existingData?.status || 'Pending Approval',
        office: existingData?.office || 'Raniganj',
        uid: currentAuthUser?.uid || registrationId
      };

      await Promise.race([
        setDoc(doc(activeDb, 'registrations', registrationId), registrationData, { merge: true }),
        timeoutPromise
      ]);

      setRegistrationStorage('registrationId', registrationId);
      try {
        setRegistrationStorage('cached_registration_data', JSON.stringify(registrationData));
      } catch (e) {}

      setLocalRegId(registrationId);
      setStatus(registrationData.status as RegistrationStatus);
      setEmployeeData(registrationData);
      console.log(`[Registration] Success. Status set to: ${registrationData.status}`);
    } catch (err: any) {
      console.error('[Registration] Fatal Error:', err);
      throw err;
    }
  };

  const resetRegistration = () => {
    const empCode = employeeData?.employeeCode || '';
    const empId = employeeData?.id || '';
    const devId = localStorage.getItem('deviceId') || '';
    if (devId) {
      invalidateEmployeeDeviceToken(empCode, devId);
    }
    clearNotificationStorageForUser(empCode || empId);
    dispatchNotificationsUpdated();
    removeRegistrationStorage('registrationId');
    removeRegistrationStorage('cached_registration_data');
    setLocalRegId(null);
    setStatus('mobile_recovery');
    setRejectionReason(undefined);
    setEmployeeData(null);
    setRecoveryMobileInput('');
  };

  // The shared browser portal needs its own account-switch action. This must
  // never invalidate the native app's device/FCM registration or notification data.
  const resetEmployeePortalSession = () => {
    if (!isEmployeePortalPath()) return;
    removeRegistrationStorage('registrationId');
    removeRegistrationStorage('cached_registration_data');
    setLocalRegId(null);
    setStatus('mobile_recovery');
    setRejectionReason(undefined);
    setEmployeeData(null);
    setRecoveryMobileInput('');
    setRecoveryError(null);
    setRecoveryLoading(false);
  };

  const contextValue = React.useMemo(
    () => ({
      status,
      rejectionReason,
      employeeData,
      submitRegistration,
      verifyMobileForRecovery,
      resetRegistration,
      resetEmployeePortalSession,
      authUser,
      recoveryMobileInput,
      setRecoveryMobileInput,
      recoveryError,
      recoveryLoading
    }),
    [
      status,
      rejectionReason,
      employeeData,
      verifyMobileForRecovery,
      resetEmployeePortalSession,
      authUser,
      recoveryMobileInput,
      recoveryError,
      recoveryLoading
    ]
  );

  return (
    <RegistrationContext.Provider value={contextValue}>
      {children}
    </RegistrationContext.Provider>
  );
};

export const useRegistration = () => {
  const context = useContext(RegistrationContext);
  if (context === undefined) {
    throw new Error('useRegistration must be used within a RegistrationProvider');
  }
  return context;
};
