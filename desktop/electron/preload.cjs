const {contextBridge,ipcRenderer}=require('electron');
contextBridge.exposeInMainWorld('exfinDesktop',{
setMonitoring:enabled=>ipcRenderer.invoke('monitoring:set',enabled),getMonitoringStatus:()=>ipcRenderer.invoke('monitoring:status'),
listTasks:()=>ipcRenderer.invoke('tasks:list'),saveTasks:tasks=>ipcRenderer.invoke('tasks:save',tasks),
onMonitoringSample:callback=>{const listener=(_event,sample)=>callback(sample);ipcRenderer.on('monitoring:sample',listener);return()=>ipcRenderer.removeListener('monitoring:sample',listener);}
});
