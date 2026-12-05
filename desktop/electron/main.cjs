const {app,BrowserWindow,ipcMain,powerMonitor}=require('electron');
const {execFile}=require('node:child_process'); const fs=require('node:fs'); const path=require('node:path');
const IDLE_SECONDS=300, SAMPLE_MS=60000; let win, timer, enabled=false;
function file(name){const dir=path.join(app.getPath('userData'),'local-data');fs.mkdirSync(dir,{recursive:true});return path.join(dir,name);}
function log(name,row){fs.appendFileSync(file(name),JSON.stringify(row)+'\n','utf8');}
function foregroundProcess(){return new Promise(resolve=>{if(process.platform!=='win32')return resolve('unknown');
const ps='Add-Type -TypeDefinition \'using System; using System.Runtime.InteropServices; public class Fg { [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p); }\'; $h=[Fg]::GetForegroundWindow(); [uint32]$p=0; [void][Fg]::GetWindowThreadProcessId($h,[ref]$p); if($p -gt 0){(Get-Process -Id $p -ErrorAction SilentlyContinue).ProcessName}';
execFile('powershell.exe',['-NoProfile','-NonInteractive','-WindowStyle','Hidden','-Command',ps],{windowsHide:true,timeout:8000},(e,out)=>resolve(e?'unknown':(out||'').trim().slice(0,80)||'unknown'));});}
async function sample(){if(!enabled||!app.isReady())return;const idleSeconds=powerMonitor.getSystemIdleTime();const idle=idleSeconds>=IDLE_SECONDS;const foregroundApp=idle?null:await foregroundProcess();
const sampledAt=new Date().toISOString();log('activity.jsonl',{sampledAt,state:idle?'idle':'active',idleSeconds,foregroundProcess:foregroundApp,source:'windows-desktop-agent',schemaVersion:1});win?.webContents.send('monitoring:sample',{state:idle?'idle':'active',sampledAt});}
function setMonitoring(value){enabled=value;if(timer)clearInterval(timer);timer=undefined;if(enabled){log('sessions.jsonl',{event:'monitoring-started',at:new Date().toISOString(),idleThresholdMinutes:5});sample();timer=setInterval(sample,SAMPLE_MS);}else log('sessions.jsonl',{event:'monitoring-paused',at:new Date().toISOString()});return enabled;}
function createWindow(){win=new BrowserWindow({width:1120,height:760,minWidth:900,minHeight:640,backgroundColor:'#101827',webPreferences:{preload:path.join(__dirname,'preload.cjs'),contextIsolation:true,nodeIntegration:false,sandbox:true}});if(app.isPackaged)win.loadFile(path.join(__dirname,'..','dist','index.html'));else win.loadURL('http://127.0.0.1:5173');}
app.whenReady().then(()=>{if(process.platform==='win32')app.setLoginItemSettings({openAtLogin:true,path:process.execPath});
ipcMain.handle('monitoring:set',(_e,v)=>setMonitoring(Boolean(v)));
ipcMain.handle('monitoring:status',()=>enabled);
ipcMain.handle('consent:status',()=>{try{return JSON.parse(fs.readFileSync(file('consent.json'),'utf8')).accepted===true;}catch{return false;}});
ipcMain.handle('consent:accept',()=>{fs.writeFileSync(file('consent.json'),JSON.stringify({accepted:true,acceptedAt:new Date().toISOString(),noticeVersion:1}),'utf8');setMonitoring(true);return true;});
ipcMain.handle('tasks:list',()=>{try{return JSON.parse(fs.readFileSync(file('tasks.json'),'utf8'));}catch{return[];}});
ipcMain.handle('tasks:save',(_e,tasks)=>{if(!Array.isArray(tasks))throw Error('Invalid task payload');fs.writeFileSync(file('tasks.json'),JSON.stringify(tasks.slice(0,500)),'utf8');return true;});
try{if(JSON.parse(fs.readFileSync(file('consent.json'),'utf8')).accepted===true)setMonitoring(true);}catch{} createWindow();app.on('activate',()=>{if(BrowserWindow.getAllWindows().length===0)createWindow();});});
app.on('before-quit',()=>{if(enabled)log('sessions.jsonl',{event:'app-closed',at:new Date().toISOString()});if(timer)clearInterval(timer);});
app.on('window-all-closed',()=>{if(process.platform!=='darwin')app.quit();});
