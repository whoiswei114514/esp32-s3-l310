'use strict';
const $ = id => document.getElementById(id);
const phaseLabels = {idle:'空闲',receiving:'接收中',draining:'等待 USB',forwarded:'USB 已接收',failed:'失败',canceled:'已停止',held:'排队待确认'};
let current = null;
let csrfToken = '';
let polling = false;
let actionBusy = false;
let uploadBusy = false;
let lastSuccess = 0;
let toastTimeout;
let networkDirty = false;
let maintenanceDirty = false;
let deviceMode = null;
let wifiDirty = false;
let scanning = false;
let scanPolling = false;
let scanFailures = 0;
let scanNetworks = [];
let firmwareValid = false;
let firmwareSelection = 0;
let logDirty = false;
let logExportBusy = false;
let weekDirty=false;
let inkDirty=false;
const inks=Array.from($('inks').querySelectorAll('input'));
$('inks').addEventListener('input',()=>inkDirty=true);
$('ink-reset').addEventListener('click',()=>{
  inks.forEach(field=>field.value=100);inkDirty=true;notify('点击保存墨量后生效');
});
$('inks').addEventListener('submit',async e=>{
  e.preventDefault();
  if(!$('ink-save').disabled && await command('/api/renderer/ink',{ink:inks.map(e=>e.valueAsNumber)})) inkDirty=false;
});
const weekdays=Array.from('一二三四五六日',day=>'周'+day);
const dayInputs=weekdays.map((name,i)=>{
  const label=document.createElement('label'),box=document.createElement('input');
  box.type='checkbox';box.value=1<<i;
  label.append(box,name);$('week-days').append(label);
  $('debug-day').add(new Option(name,String(i+1)));
  return box;
});
function timeValue(text) {
  const parts=/^(\d{1,2})[:：]([0-5]\d)$/.exec(text);
  return parts?Number(parts[1])*60+Number(parts[2]):NaN;
}
function scheduleForm() {
  const start=timeValue($('week-start').value),end=timeValue($('week-end').value);
  const days=dayInputs.reduce((mask,box)=>box.checked?mask|Number(box.value):mask,0);
  const enabled=$('week-on').checked;
  const problem=enabled&&!days?'请至少选择一天':!(start<1440 && end>start && end<=start+1440)?
    '结束须晚于开始，最长 24 小时。跨日请填写 24:00 以上。':'';
  text('week-preview',problem || (end>=1440?`次日 ${String(Math.floor(end/60)-24).padStart(2,'0')}:${String(end%60).padStart(2,'0')}`:'当天结束'));
  return problem?null:{enabled,start,end,days};
}
$('weekly').addEventListener('input',()=>{weekDirty=true;scheduleForm();});
$('weekly').addEventListener('submit',async e=>{
  e.preventDefault();
  const body=scheduleForm();
  if(!body || $('week-save').disabled) return;
  if(await command('/api/quiet/schedule',body)) weekDirty=false;
});

function bytes(value) {
  value = Number(value) || 0;
  if (value < 1024) return `${value} B`;
  if (value < 1048576) return `${(value/1024).toFixed(1)} KiB`;
  return `${(value/1048576).toFixed(2)} MiB`;
}
function duration(ms) {
  const seconds = Math.max(0, Math.floor(Number(ms || 0) / 1000));
  const hours = Math.floor(seconds / 3600);
  const minutes = Math.floor(seconds / 60) % 60;
  return hours ? `${hours} 小时 ${minutes} 分` : `${minutes} 分 ${seconds % 60} 秒`;
}
function runTime(ms) {
  const seconds = Math.floor(Number(ms || 0) / 1000);
  return [Math.floor(seconds/3600),Math.floor(seconds/60)%60,seconds%60].map(n=>String(n).padStart(2,'0')).join(':');
}
function text(id,value) { $(id).textContent = String(value ?? '--'); }
function dot(id,type) { $(id).className = `dot ${type || ''}`; }
function badge(id,label,type) { text(id,label); $(id).className = `badge ${type || ''}`; }
function notify(message,error=false) {
  clearTimeout(toastTimeout);
  $('toast').textContent = message;
  $('toast').className = `toast${error ? ' error' : ''}`;
  $('toast').hidden = false;
  toastTimeout = setTimeout(()=>$('toast').hidden=true,5000);
}
function diagnostic(id,items) {
  const target = $(id);
  target.replaceChildren();
  items.forEach(([label,value])=>{
    const dt=document.createElement('dt'),dd=document.createElement('dd');
    dt.textContent=label;
    dd.textContent=String(value ?? '--');
    target.append(dt,dd);
  });
}
function rows(id,items,callback) {
  $(id).replaceChildren();
  items.forEach(item=>{
    const row=document.createElement('tr');
    callback(item).forEach(value=>{
      const cell=document.createElement('td');
      cell.textContent=String(value ?? '--');
      row.append(cell);
    });
    if(item.reason) row.title=item.reason;
    $(id).append(row);
  });
}
function updateControls() {
  if(!current) return;
  const busy=actionBusy || uploadBusy || logExportBusy || current.system.storageBusy || current.system.networkBusy || current.system.configPending || current.system.logExporting;
  const active=current.job.active;
  $('week-save').disabled=busy || active || !current.quietHours?.quietStart;
  $('ink-save').disabled=busy || active || !current.printing?.ready;
  text('week-hint',active?'任务结束后可保存':'');
  $('cancel').disabled=busy || !active;
  $('resume').disabled=busy || active || !current.job.recoveryRequired || !current.printer.ready || current.printer.fault;
  ['save-network','save-maintenance','reboot'].forEach(id=>$(id).disabled=busy || active);
  $('print-maintenance').disabled=busy || active || current.printing?.unsupportedPrinter || !current.maintenance.templateReady || !current.printer.ready || current.job.recoveryRequired;
  $('upload-template').disabled=busy || active || !$('template-file').files.length;
  $('upgrade-firmware').disabled=busy || active || !current.ota?.available || !firmwareValid || !$('firmware-password').value;
  $('firmware-file').disabled=busy || active;
  $('firmware-password').disabled=busy || active;
  const photo=current.photo;
  $('save-wifi').disabled=busy || active;
  $('wifi-scan').disabled=busy || active || scanning;
  const enabled=$('wifi-enabled').checked;
  ['wifi-ssid','wifi-open'].forEach(id=>$(id).disabled=!enabled);
  $('wifi-choice').disabled=busy || active || (!enabled && !scanNetworks.length);
  $('wifi-password').disabled=!enabled || $('wifi-open').checked;
  $('save-logs').disabled=busy || !current.logging;
  $('log-level').disabled=busy || !current.logging;
  $('log-enabled').disabled=busy || !current.logging;
  $('export-logs').disabled=busy || !current.logging?.ready || current.logging?.exporting;
  $('confirm-held').disabled=busy || !active || current.job.phase!=='held';
  $('cancel-held').disabled=busy || !active || current.job.phase!=='held';
  $('run-debug').disabled=busy;
  if(photo) {
    const processing=busy || active || photo.busy;
    $('photo-check').disabled=processing;
    $('photo-rearm').disabled=processing || !photo.fileReady || !photo.attempted || current.job.recoveryRequired;
    $('photo-pass').disabled=processing || !photo.attempted || photo.received!==photo.rawBytes || photo.forwarded!==photo.rawBytes;
    $('photo-fail').disabled=processing || !photo.attempted;
    $('photo-upload').disabled=processing || photo.fileReady || !$('photo-file').files.length;
  }
}
function render(data) {
  current=data;
  csrfToken=data.token;
  const {network:n,printer:p,job:j,maintenance:m,system:s}=data;
  text('ap-name',n.ssid);text('ap-ip',n.ip);text('raw-port',n.rawPort??'已关闭');text('web-port',n.webPort);
  const isProbe=Boolean(s.probeOnly);
  const isPhoto=Boolean(s.photoTest);
  const isProduction=Boolean(s.production);
  const mode=isProbe?'probe':isPhoto?'photo':'jobs';
  const modeKey=`${mode}/${isProduction}`;
  if(deviceMode!==modeKey) {
    deviceMode=modeKey;
    document.querySelector('[data-view="probe"]').hidden=!isProbe;
    document.querySelector('[data-view="photo"]').hidden=!isPhoto;
    document.querySelector('[data-view="jobs"]').hidden=isProbe;
    document.querySelector('[data-view="maintenance"]').hidden=isProbe || isPhoto;
    $('station-settings').hidden=!isProduction;
    $('firmware-settings').hidden=!isProduction;
    document.querySelectorAll('[data-station]').forEach(element=>element.hidden=!isProduction);
    if(isPhoto) $('photo-preview').src='/photo-test.png';
    text('device-brand',isProbe?'L310 USB 探针':'EPSON L310');
    document.querySelector(`[data-view="${mode}"]`).click();
  }
  const unsupportedPrinter=isProduction && p.connected && data.printing?.unsupportedPrinter===true;
  if(isProduction) text('device-brand',unsupportedPrinter?p.model||'USB 打印机':'EPSON L310');
  $('raw-notice').hidden=!unsupportedPrinter;
  $('image-print').hidden=!isProduction || unsupportedPrinter;
  $('ink-settings').hidden=unsupportedPrinter || !data.printing?.ink;
  if(!inkDirty && data.printing?.ink && !$('inks').contains(document.activeElement))
    inks.forEach((field,i)=>field.value=data.printing.ink[i]);
  $('quiet-hours-panel').hidden=!data.quietHours;
  $('debug-panel').hidden=!isProduction;
  if(data.quietHours) {
    const clock=data.quietHours;
    const days=clock.days??31;
    if(!weekDirty && clock.quietStart && !$('weekly').contains(document.activeElement)) {
      $('week-on').checked=clock.enabled!==false;
      $('week-start').value=clock.quietStart;
      $('week-end').value=clock.quietEnd;
      dayInputs.forEach((box,i)=>box.checked=!!(days&(1<<i)));
      scheduleForm();
    }
    badge('quiet-badge',clock.enabled===false?'已关闭':!clock.trusted?'等待校时 · 暂不限制':clock.quiet?'限制中':'正常时段',clock.blocked || !clock.trusted?'warn':'good');
    diagnostic('quiet-info',[
      ['北京时间',clock.localTime?`${clock.localTime} ${weekdays[clock.weekday-1]||''}`:'未同步'],
      ['限制时段',clock.quietStart?`${clock.quietStart}–${clock.quietEnd}`:'不可用'],
      ['每周开始日',weekdays.filter((_,i)=>days&(1<<i)).join('、')||'无'],
      ['校时状态',clock.trusted?'已同步':clock.state==='stale'?'已过期':'未同步'],
      ['等待任务',j.active && j.phase==='held'?`#${j.id} · ${j.peer}`:'无']
    ]);
    $('held-actions').hidden=!j.active || j.phase!=='held';
  }
  if(isProbe) renderProbe(data.probe||{},p.controller);
  text('station-count',n.stations);
  text('network-raw-port',n.rawPort?`${n.rawPort} / TCP`:'已关闭');
  text('network-ap-ip',n.ip);
  text('link-label',n.sta?.connected?'内网已就绪':n.ready?'直连已就绪':'热点未就绪');dot('link-dot',n.ready?'good':'warn');
  if(isProduction) renderWifi(n);
  if(isPhoto) renderPhoto(data.photo);
  text('printer-label',isProbe?(data.probe?.connected?'USB 已枚举':'等待 USB 设备'):p.fault?'USB 故障':p.ready?'打印机已连接':'等待 USB 打印机');
  dot('printer-dot',p.fault?'error':(isProbe?data.probe?.connected:p.ready)?'good':'warn');
  text('usb-state',p.connected?'已连接':'未连接');
  const valid=p.status.fresh;
  text('paper-state',valid?(p.status.paperEmpty?'缺纸':'有纸'):'未知');
  text('error-state',p.fault?'USB 错误':valid?(p.status.noError?'未报告错误':'报告错误'):'未知');
  text('total-jobs',s.totalJobs);
  badge('job-badge',phaseLabels[j.phase]||j.phase,j.active?'warn':j.phase==='failed'?'error':j.phase==='forwarded'?'good':'');
  text('current-title',j.id?`任务 #${String(j.id).padStart(4,'0')}`:'暂无活动任务');
  text('job-peer',j.peer||'--');
  text('job-received',bytes(j.received));text('job-forwarded',bytes(j.forwarded));text('job-queued',bytes(j.queued));
  text('buffer-label',`${bytes(j.queued)} / ${bytes(j.capacity)}`);
  $('buffer-progress').value=j.capacity?j.queued/j.capacity*100:0;
  text('job-result',j.reason||p.error||'');
  $('recovery-alert').hidden=!j.recoveryRequired;
  const recoverySeconds=Math.ceil((j.recoveryRemainingMs||0)/1000);
  const recoveryCountdown=`${Math.floor(recoverySeconds/60)}:${String(recoverySeconds%60).padStart(2,'0')}`;
  text('recovery-text',j.recoveryCounting
    ? `任务已中断，连续空闲 ${recoveryCountdown} 后自动允许新任务；不会重印失败任务`
    : '任务正在收尾；结束后连续空闲 15 分钟自动允许新任务');
  rows('history',data.history,h=>[`#${String(h.id).padStart(4,'0')}`,h.source==='maintenance'?'四色维护':h.source==='photo'?'图片测试':h.source==='ipp'?'IPP':h.peer,bytes(h.received),bytes(h.forwarded),phaseLabels[h.phase]||h.phase]);
  $('history-empty').hidden=data.history.length>0;
  diagnostic('usb-diagnostics',[
    ['型号',p.model||'未知'],['VID / PID',`${p.vid} / ${p.pid}`],['接口 / 协议',`${p.interface} / ${p.protocol}`],
    ['Bulk OUT / IN',`${p.outEndpoint} / ${p.inEndpoint}`],['最大包长',`${p.maxPacket} B`],
    ['USB Class 状态',p.status.fresh?p.status.raw:p.status.unsupported?'不支持':'未知或过期'],
    ['墨量 / 卡纸','厂商详细状态未知'],['Device ID',p.idTruncated?'已截断':'完整或未提供'],
    ['USB 发送次数',j.usbOutTransfers||0],['USB 等待',duration(j.usbOutWaitMs)],
    ['单次最长等待',`${j.usbOutMaxMs||0} ms`],['USB 回复',bytes(j.usbReplyBytes)],
    ['IPP 默认输入',`${data.printing?.defaultInputDpi||300} DPI`],
    ['图像输出',`${data.printing?.outputDpi||360} DPI`]
  ]);
  text('device-id',p.deviceId||'--');
  if(!networkDirty && document.activeElement!==$('ssid') && document.activeElement!==$('channel')) {
    $('ssid').value=n.ssid;$('channel').value=String(n.channel);
  }
  if(!maintenanceDirty && document.activeElement!==$('idle-hours') && document.activeElement!==$('maintenance-enabled')) {
    $('idle-hours').value=m.idleHours;$('maintenance-enabled').checked=m.enabled;
  }
  badge('maintenance-badge',!m.templateReady?'等待模板':m.uploading?'上传中':m.enabled?'已启用':'已关闭',m.templateReady&&m.enabled?'good':'');
  const timerNotice=m.timerState==='waiting-clock'?'等待校时':m.timerState==='saving'?'等待保存计时':'';
  text('idle-time',timerNotice||duration(m.idleMs));
  text('next-maintenance',!m.enabled?'已关闭':!m.templateReady?'等待模板':timerNotice||(m.remainingMs<=0?'已到期，等待就绪':duration(m.remainingMs)));
  text('maintenance-message',m.message);
  text('template-size',m.templateReady?bytes(m.templateBytes):'未安装');
  text('template-sha',m.sha256||'--');
  diagnostic('system-info',[
    ['Arduino',s.arduino],['ESP-IDF',s.idf],['Flash',`${s.flashBytes/1048576} MiB`],
    ['固件',s.firmware||'--'],
    ['PSRAM',`${(s.psramBytes/1048576).toFixed(2)} MiB`],['内部空闲内存',bytes(s.internalFree)],
    ['累计失败 / 停止',s.totalFailures]
  ]);
  if(isProduction) {
    const ota=data.ota||{};
    badge('firmware-badge',ota.available?'OTA 已就绪':'OTA 不可用',ota.available?'good':'warn');
    diagnostic('firmware-info',[
      ['当前版本',ota.version||s.firmware],['当前 / 更新槽',`${ota.runningSlot||'--'} / ${ota.updateSlot||'--'}`],
      ['固件上限',bytes(ota.maxBytes)],['型号',ota.product||'--']
    ]);
  }
  text('uptime',`运行 ${duration(s.uptimeMs)}`);
  $('log-settings-panel').hidden=!data.logging;
  if(data.logging) {
    const log=data.logging;
    text('log-capacity',bytes(log.capacityBytes));
    text('log-used',bytes(log.usedBytes));
    text('log-pending',log.pendingRecords||0);
    text('log-dropped',log.dropped||0);
    text('log-state',!log.ready?'存储不可用':log.settingsPending?'待保存':log.enabled?'记录中':'已关闭');
    text('log-message',log.error||'');
    if(!logDirty && !['log-level','log-enabled'].includes(document.activeElement?.id)) {
      $('log-level').value=String(log.level);
      $('log-enabled').checked=Boolean(log.enabled);
    }
  }
  rows('logs',data.logs,l=>[runTime(l.ms),l.level,l.text]);
  Array.from($('logs').children).forEach((row,index)=>row.children[1].className=`log-level-${data.logs[index].level.toLowerCase()}`);
  updateControls();
  window.dispatchEvent(new CustomEvent('l310-status',{detail:data}));
  if(isProbe || isPhoto) {
    ['cancel','resume','print-maintenance','upload-template','save-maintenance'].forEach(id=>$(id).disabled=true);
    if(isPhoto) {
      $('cancel').disabled=actionBusy || uploadBusy || !j.active;
      $('resume').disabled=actionBusy || uploadBusy || j.active || !j.recoveryRequired || !p.ready || p.fault;
    }
  }
}
function renderWifi(network) {
  const sta=network.sta||{};
  const labels={disabled:'未启用',connecting:'连接中',connected:'已连接',retry:'等待重连'};
  text('lan-name',sta.ssid||'--');text('lan-ip',sta.ip||'--');
  text('wifi-ip',sta.ip||'--');
  text('wifi-print-address',sta.connected?`${sta.ip}:${network.rawPort}`:'--');
  if(sta.connected && network.ippPort) text('wifi-print-address',`ipp://${sta.ip}:${network.ippPort}/ipp/print`);
  badge('wifi-badge',labels[sta.phase]||'未启用',sta.connected?'good':sta.enabled?'warn':'');
  text('wifi-message',sta.connected?`${sta.rssi} dBm`:
    sta.phase==='retry'?`连接失败，原因码 ${sta.disconnectReason}，${Math.ceil(sta.retryMs/1000)} 秒后重试`:'');
  if(!wifiDirty && !['wifi-ssid','wifi-password'].includes(document.activeElement?.id)) {
    $('wifi-enabled').checked=Boolean(sta.enabled);
    $('wifi-open').checked=Boolean(sta.open);
    $('wifi-ssid').value=sta.ssid||'';
  }
}
function renderPhoto(photo) {
  if(!photo) return;
  const labels={waiting:photo.fileReady?'等待打印机':'等待数据',checking:'校验中',streaming:'解压与转发',draining:'等待 USB',review:'待纸面确认',failed:'已停止',passed:'纸面通过'};
  badge('photo-badge',labels[photo.phase]||photo.phase,photo.passed?'good':photo.phase==='failed'?'error':photo.busy?'warn':'');
  text('photo-name',photo.image);
  text('photo-dpi',`${photo.dpiX} × ${photo.dpiY} DPI`);
  text('photo-latch',photo.attempted?'已锁定':'一次');
  diagnostic('photo-details',[
    ['原图',`${photo.imageWidth} × ${photo.imageHeight} px`],
    ['纸面尺寸',`${photo.imageWidthMm.toFixed(1)} × ${photo.imageHeightMm.toFixed(1)} mm`],
    ['打印数据',bytes(photo.rawBytes)],['压缩存储',bytes(photo.compressedBytes)],
    ['文件区剩余',bytes(photo.filesystemFree)],['解压工作区',bytes(photo.workspaceBytes)],
    ['累计尝试',photo.attempts]
  ]);
  const checking=photo.phase==='checking';
  const count=checking?photo.checkedBytes:photo.forwarded;
  text('photo-progress-label',checking?'数据校验':'USB 转发');
  text('photo-progress-text',`${bytes(count)} / ${bytes(photo.rawBytes)}`);
  $('photo-progress').value=photo.rawBytes?count/photo.rawBytes*100:0;
  text('photo-message',photo.phase==='review'?'USB 已确认接收整页，纸面结果待确认':
    photo.phase==='waiting'?(photo.fileReady?'图片数据就绪，等待 L310':'等待安装图片数据'):
    photo.phase==='passed'?'纸面测试通过':photo.message);
  text('photo-stored-size',photo.fileReady?`${bytes(photo.compressedBytes)} · 已校验`:'未安装');
  text('photo-sha',photo.imageSha256);
}
async function readScan() {
  if(scanPolling) return;
  scanPolling=true;
  const controller=new AbortController();
  const timeout=setTimeout(()=>controller.abort(),5000);
  try {
    const response=await fetch('/api/wifi/scan',{cache:'no-store',signal:controller.signal});
    if(!response.ok) throw Error(`HTTP ${response.status}`);
    const data=await response.json();
    scanFailures=0;
    scanning=Boolean(data.scanning);
    if(!scanning) {
      scanNetworks=data.networks||[];
      $('wifi-choice').replaceChildren(new Option('--',''));
      const seen=new Set();
      scanNetworks.forEach(network=>{
        if(seen.has(network.ssid)) return;
        seen.add(network.ssid);
        const option=new Option(`${network.ssid} (${network.rssi} dBm)`,network.ssid);
        $('wifi-choice').append(option);
      });
      if(data.error) notify(data.error,true);
      else notify(scanNetworks.length?`扫描完成，找到 ${scanNetworks.length} 个 2.4 GHz 网络`:'未扫描到 2.4 GHz 网络',!scanNetworks.length);
    }
  } catch(error) {
    if(++scanFailures>=6) {scanning=false;notify(error.name==='AbortError'?'Wi-Fi 扫描轮询超时，请重试':error.message,true);}
  }
  finally {clearTimeout(timeout);scanPolling=false;updateControls();}
}
function renderProbe(p,controller) {
  const r=p.report;
  const hex=(value,digits=2)=>Number(value||0).toString(16).toUpperCase().padStart(digits,'0');
  text('probe-connected',p.connected?'已枚举':p.hasReport?'历史记录':'等待设备');
  text('probe-storage',!p.storageReady?'不可用':p.saved?'已保存':p.hasReport?'保存中':'就绪');
  text('probe-sequence',p.sequence||'--');
  text('probe-error',p.error||r?.idError||r?.statusError||'');
  const controllerFields=[
    ['控制器角色',controller?.controllerMode==='host'?'Host 主机':
      controller?.controllerMode==='device'?'Device 从机':controller?'未初始化':'未检查'],
    ['PHY 路由',controller?.phy?.routing==='otg_internal'?'内部 PHY → USB OTG':
      controller?.phy?.routing==='serial_jtag_internal'?'内部 PHY → Serial/JTAG':controller?.phy?.routing||'未检查'],
    ['根端口信号',typeof controller?.rootPortAttached!=='boolean'?'未检查':
      controller.rootPortAttached?'检测到设备':'未检测到设备'],
    ['D+ / D−',typeof controller?.lineState==='number'?
      `${Number(controller.dpLevel)} / ${Number(controller.dmLevel)}`:'未检查'],
    ['VBUS 电压','未测量']
  ];
  const deviceFields=r?[
    ['厂商',r.manufacturer||'--'],['产品',r.product||'--'],['序列号',r.serial||'--'],
    ['VID / PID',`${hex(r.vid,4)} / ${hex(r.pid,4)}`],['USB 速度',r.speed],
    ['当前配置',r.activeConfiguration],['命令集',r.commands||'未提供'],
    ['设备 ID',r.idTruncated?'已截断':'完整或未提供'],
    ['描述符',r.descriptorMalformed?'格式异常':r.configurationTruncated||r.entriesTruncated?'已截断':'完整'],
    ['记录来源',p.seenThisBoot?'本次连接':'Flash 历史记录']
  ]:[['设备','尚未捕获 USB 描述符']];
  diagnostic('probe-device',[...controllerFields,...deviceFields]);
  rows('probe-interfaces',r?.interfaces||[],i=>[i.number,i.alternate,hex(i.class),hex(i.subclass),i.protocol,i.endpoints]);
  const types=['Control','Isochronous','Bulk','Interrupt'];
  rows('probe-endpoints',r?.endpoints||[],e=>[`${e.interface} / ${e.alternate}`,`0x${hex(e.address)}`,e.direction,types[e.type]||e.type,`${e.maxPacket} B`]);
  text('probe-device-id',r?.deviceId||'--');
  text('probe-raw-descriptors',r?`Device:\n${r.deviceDescriptorHex}\n\nConfiguration:\n${r.configurationHex}\n\nDevice ID:\n${r.rawDeviceIdHex}`:'--');
}
async function refresh() {
  if(polling || uploadBusy || logExportBusy) return;
  polling=true;
  const controller=new AbortController();
  const timeout=setTimeout(()=>controller.abort(),5000);
  try {
    const response=await fetch('/api/status',{cache:'no-store',signal:controller.signal});
    if(!response.ok) throw Error(`HTTP ${response.status}`);
    render(await response.json());
    lastSuccess=Date.now();
    $('connection-alert').hidden=true;
  } catch(error) {
    if(!lastSuccess || Date.now()-lastSuccess>5000) {
      $('connection-alert').hidden=false;
      text('link-label','连接中断');dot('link-dot','error');
    }
  } finally {
    clearTimeout(timeout);polling=false;
  }
}
async function command(path,body={}) {
  if(actionBusy || uploadBusy) return false;
  actionBusy=true;updateControls();
  const controller=new AbortController();
  const timeout=setTimeout(()=>controller.abort(),10000);
  try {
    const response=await fetch(path,{method:'POST',headers:{'Content-Type':'application/json','X-L310-Token':csrfToken},body:JSON.stringify(body),signal:controller.signal});
    const data=await response.json();
    if(!response.ok) throw Error(data.message||`HTTP ${response.status}`);
    notify(data.message||'设置已保存');
    return true;
  } catch(error) {notify(error.message==='The operation was aborted.'?'请求超时':error.message,true);return false;}
  finally {clearTimeout(timeout);actionBusy=false;updateControls();refresh();}
}
document.querySelectorAll('.tab').forEach(tab=>tab.addEventListener('click',()=>{
  document.querySelectorAll('.tab').forEach(item=>{
    const selected=item===tab;item.classList.toggle('selected',selected);item.setAttribute('aria-selected',String(selected));
  });
  document.querySelectorAll('.view').forEach(view=>view.hidden=view.id!==`view-${tab.dataset.view}`);
}));
for(let channel=1;channel<=11;channel++) {
  const option=document.createElement('option');option.value=channel;option.textContent=String(channel);$('channel').append(option);
}
$('refresh').addEventListener('click',refresh);
async function confirmHeldJob() {
  const id=current?.job.id;
  if(!id || current.job.phase!=='held' || actionBusy) return;
  actionBusy=true;updateControls();
  const controller=new AbortController();
  const timeout=setTimeout(()=>controller.abort(),10000);
  let challenge;
  try {
    const response=await fetch('/api/quiet/challenge',{method:'POST',
      headers:{'Content-Type':'application/json','X-L310-Token':csrfToken},
      body:JSON.stringify({id}),signal:controller.signal});
    challenge=await response.json();
    if(!response.ok) throw Error(challenge.message||`HTTP ${response.status}`);
  } catch(error) {notify(error.message,true);}
  finally {clearTimeout(timeout);actionBusy=false;updateControls();}
  if(challenge?.nonce && confirm(`二次确认：立即打印等待中的任务 #${id}？打印机会产生噪音；取消则继续排队。`)) {
    await command('/api/quiet/confirm',{id,nonce:challenge.nonce,confirmed:true});
  }
}
window.l310ConfirmHeld=confirmHeldJob;
$('confirm-held').addEventListener('click',confirmHeldJob);
$('cancel-held').addEventListener('click',()=>{
  const id=current?.job.id;
  if(id && confirm(`取消等待中的任务 #${id}？`)) command('/api/cancel',{id});
});
$('debug-command').addEventListener('change',()=>{
  const preview=$('debug-command').value==='time-preview';
  $('debug-day').disabled=$('debug-hour').disabled=$('debug-minute').disabled=!preview;
});
$('debug-command').dispatchEvent(new Event('change'));
$('debug-form').addEventListener('submit',async event=>{
  event.preventDefault();
  if(actionBusy || uploadBusy) return;
  const body={command:$('debug-command').value};
  if(body.command==='time-preview') {
    body.weekday=Number($('debug-day').value);
    body.hour=Number($('debug-hour').value);body.minute=Number($('debug-minute').value);
  }
  actionBusy=true;updateControls();
  const controller=new AbortController(),timeout=setTimeout(()=>controller.abort(),10000);
  try {
    const response=await fetch('/api/debug',{method:'POST',headers:{
      'Content-Type':'application/json','X-L310-Token':csrfToken},body:JSON.stringify(body),signal:controller.signal});
    const result=await response.json();
    $('debug-result').textContent=JSON.stringify(result,null,2);
    if(!response.ok) throw Error(result.message||`HTTP ${response.status}`);
  } catch(error) {notify(error.message,true);}
  finally {clearTimeout(timeout);actionBusy=false;updateControls();refresh();}
});
$('export-probe').addEventListener('click',()=>{
  const link=document.createElement('a');
  link.href='/api/probe';
  link.download='l310-probe.json';
  link.click();
});
$('log-form').addEventListener('input',()=>logDirty=true);
$('log-form').addEventListener('submit',async event=>{
  event.preventDefault();
  if(await command('/api/logging',{level:Number($('log-level').value),enabled:$('log-enabled').checked})) {
    logDirty=false;
    await refresh();
  }
});
$('export-logs').addEventListener('click',async()=>{
  if($('export-logs').disabled) return;
  logExportBusy=true;updateControls();
  const controller=new AbortController();
  const timeout=setTimeout(()=>controller.abort(),30000);
  let url;
  try {
    const response=await fetch('/api/logs/export',{cache:'no-store',headers:{'X-L310-Token':csrfToken},signal:controller.signal});
    if(!response.ok) {
      let data;try{data=await response.json();}catch{}
      throw Error(data?.message||`HTTP ${response.status}`);
    }
    const blob=await response.blob();
    if(!blob.size) throw Error('日志导出为空');
    url=URL.createObjectURL(blob);
    const link=document.createElement('a');
    link.href=url;
    link.download=`l310-logs-${new Date().toISOString().replace(/[:.]/g,'-')}.ndjson`;
    document.body.append(link);link.click();link.remove();
    notify('日志已导出');
  } catch(error) {notify(error.name==='AbortError'?'日志导出超时':error.message,true);}
  finally {
    clearTimeout(timeout);
    if(url) setTimeout(()=>URL.revokeObjectURL(url),1000);
    logExportBusy=false;updateControls();refresh();
  }
});
$('network-form').addEventListener('input',()=>networkDirty=true);
$('show-password').addEventListener('change',()=>{
  $('ap-password').type=$('show-password').checked?'text':'password';
});
$('maintenance-form').addEventListener('input',()=>maintenanceDirty=true);
$('wifi-form').addEventListener('input',()=>{wifiDirty=true;updateControls();});
$('wifi-show-password').addEventListener('change',()=>{
  $('wifi-password').type=$('wifi-show-password').checked?'text':'password';
});
$('wifi-choice').addEventListener('change',()=>{
  const chosen=$('wifi-choice').value;
  if(chosen) $('wifi-enabled').checked=true;
  $('wifi-ssid').value=chosen;
  const selected=scanNetworks.find(network=>network.ssid===chosen);
  if(selected) $('wifi-open').checked=!selected.secure;
  wifiDirty=true;updateControls();
});
$('wifi-scan').addEventListener('click',async()=>{
  if(await command('/api/wifi/scan')) {scanning=true;scanFailures=0;updateControls();}
});
$('wifi-form').addEventListener('submit',async event=>{
  event.preventDefault();
  const ssid=$('wifi-ssid').value,password=$('wifi-password').value;
  if($('wifi-enabled').checked && (!ssid || new TextEncoder().encode(ssid).length>32)) return notify('Wi-Fi 名称须为 1-32 字节',true);
  if(password && !$('wifi-open').checked && !/^[\x20-\x7e]{8,63}$/.test(password) && !/^[0-9a-fA-F]{64}$/.test(password)) return notify('Wi-Fi 密码须为 8-63 个 ASCII 字符或 64 位十六进制 PSK',true);
  if(await command('/api/wifi',{ssid,password,enabled:$('wifi-enabled').checked,open:$('wifi-open').checked})) {
    wifiDirty=false;$('wifi-password').value='';$('wifi-password').type='password';$('wifi-show-password').checked=false;
  }
});
$('network-form').addEventListener('submit',async event=>{
  event.preventDefault();
  const ssid=$('ssid').value;
  const password=$('ap-password').value;
  if(new TextEncoder().encode(ssid).length>32) return notify('热点名称不能超过 32 字节',true);
  if(password && !/^[\x20-\x7e]{8,63}$/.test(password)) return notify('新密码须为 8-63 个 ASCII 字符',true);
  if(await command('/api/network',{ssid,channel:Number($('channel').value),password})) {
    networkDirty=false;
    $('ap-password').value='';
    $('show-password').checked=false;
    $('ap-password').type='password';
  }
});
$('maintenance-form').addEventListener('submit',async event=>{
  event.preventDefault();
  if(await command('/api/maintenance',{enabled:$('maintenance-enabled').checked,idleHours:Number($('idle-hours').value)})) maintenanceDirty=false;
});
$('cancel').addEventListener('click',()=>{if(confirm('停止转发当前任务？已经发给打印机的数据无法撤回。')) command('/api/cancel');});
$('resume').addEventListener('click',()=>{if(confirm('已取消电脑上的旧任务，并处理好打印机中的残留数据？')) command('/api/resume');});
$('reboot').addEventListener('click',()=>{if(confirm('重启 ESP32-S3？')) command('/api/reboot');});
$('print-maintenance').addEventListener('click',()=>{if(confirm('立即打印四色维护页？将使用一张纸。')) command('/api/maintenance/print');});
$('template-file').addEventListener('change',updateControls);
$('photo-check').addEventListener('click',()=>command('/api/photo/dry-run'));
$('photo-rearm').addEventListener('click',()=>{
  if(confirm('再自动打印一张 A4 测试页？请确认打印机中的残留任务已清理。')) command('/api/photo/rearm');
});
$('photo-pass').addEventListener('click',()=>{
  if(confirm('实际纸面完整出纸、全彩色且未裁切，确认测试通过？')) command('/api/photo/confirm',{passed:true});
});
$('photo-fail').addEventListener('click',()=>command('/api/photo/confirm',{passed:false}));
$('photo-file').addEventListener('change',updateControls);
$('photo-upload').addEventListener('click',()=>{
  const file=$('photo-file').files[0];
  if(!file || uploadBusy || !current?.photo) return;
  if(file.size!==current.photo.compressedBytes) return notify('测试图片数据大小不匹配',true);
  uploadBusy=true;updateControls();$('photo-upload-progress').hidden=false;$('photo-upload-progress').value=0;
  const request=new XMLHttpRequest();
  request.open('POST','/api/photo/template');
  request.setRequestHeader('Content-Type','application/octet-stream');
  request.setRequestHeader('X-L310-Token',csrfToken);
  request.timeout=600000;
  request.upload.onprogress=event=>{if(event.lengthComputable) $('photo-upload-progress').value=event.loaded/event.total*100;};
  const finish=()=>{uploadBusy=false;$('photo-upload-progress').hidden=true;updateControls();refresh();};
  request.onload=()=>{
    let result;try{result=JSON.parse(request.responseText);}catch{result={message:'图片安装响应异常'};}
    notify(result.message||'图片数据已安装',request.status!==200);finish();
  };
  request.onerror=request.ontimeout=()=>{notify('图片安装中断，原有文件保留',true);finish();};
  request.send(file);
});
$('upload-template').addEventListener('click',()=>{
  const file=$('template-file').files[0];
  if(!file || uploadBusy) return;
  if(!file.size || file.size>2097152) return notify('模板必须非空，且不超过 2 MiB',true);
  uploadBusy=true;updateControls();$('upload-progress').hidden=false;$('upload-progress').value=0;
  const request=new XMLHttpRequest();
  request.open('POST','/api/maintenance/template');
  request.setRequestHeader('Content-Type','application/octet-stream');
  request.setRequestHeader('X-L310-Token',csrfToken);
  request.timeout=60000;
  request.upload.onprogress=event=>{if(event.lengthComputable) $('upload-progress').value=event.loaded/event.total*100;};
  const finish=()=>{uploadBusy=false;$('upload-progress').hidden=true;updateControls();refresh();};
  request.onload=()=>{
    let result;try{result=JSON.parse(request.responseText);}catch{result={message:'模板上传响应异常'};}
    notify(result.message||'模板已上传',request.status!==200);finish();
  };
  request.onerror=request.ontimeout=()=>{notify('模板上传中断，原有模板保持不变',true);finish();};
  request.send(file);
});
$('firmware-password').addEventListener('input',updateControls);
$('firmware-file').addEventListener('change',async()=>{
  const selection=++firmwareSelection;
  firmwareValid=false;updateControls();
  const file=$('firmware-file').files[0];
  text('firmware-message','');
  if(!file) return;
  try {
    if(file.size<=320 || file.size>(current?.ota?.maxBytes||3145728)) throw Error('应用固件大小不匹配');
    const raw=await file.slice(0,320).arrayBuffer();
    if(selection!==firmwareSelection) return;
    const data=new Uint8Array(raw),view=new DataView(raw);
    const product=new TextDecoder().decode(data.slice(288,304)).replace(/\0.*$/,'');
    if(data.length!==320 || data[0]!==0xe9 || !data[1] || data[1]>16 || view.getUint16(12,true)!==9 ||
       data[23]!==1 || view.getUint32(32,true)!==0xabcd5432 || product!=='L310-S3-OTA1' ||
       view.getUint32(304,true)!==3145728 || view.getUint32(308,true)!==3211264 ||
       view.getUint32(312,true)!==2031616 || view.getUint32(316,true)!==5242880) {
      throw Error('不是兼容的 L310 ESP32-S3 OTA 应用固件');
    }
    firmwareValid=true;
    text('firmware-message',`${file.name} · ${bytes(file.size)}`);
  } catch(error) {if(selection===firmwareSelection) text('firmware-message',error.message);}
  updateControls();
});
$('firmware-form').addEventListener('submit',async event=>{
  event.preventDefault();
  if($('upgrade-firmware').disabled || uploadBusy) return;
  const file=$('firmware-file').files[0],password=$('firmware-password').value;
  if(!file || !/^[\x20-\x7e]{8,63}$/.test(password)) return notify('请输入当前热点密码',true);
  if(!confirm(`升级 ${file.name} 并重启设备？`)) return;
  uploadBusy=true;updateControls();
  $('firmware-progress').hidden=false;$('firmware-progress').value=0;
  const request=new XMLHttpRequest();
  request.open('POST','/api/firmware');
  request.setRequestHeader('Content-Type','application/octet-stream');
  request.setRequestHeader('X-L310-Token',csrfToken);
  request.setRequestHeader('X-L310-Password',password);
  request.timeout=180000;
  request.upload.onprogress=event=>{if(event.lengthComputable) $('firmware-progress').value=event.loaded/event.total*100;};
  const finish=()=>{uploadBusy=false;$('firmware-progress').hidden=true;$('firmware-password').value='';updateControls();setTimeout(refresh,2500);};
  request.onload=()=>{
    let result;try{result=JSON.parse(request.responseText);}catch{result={message:'固件升级响应异常'};}
    text('firmware-message',result.message);
    notify(result.message||'固件已校验',request.status!==200);
    finish();
  };
  request.onerror=request.ontimeout=()=>{text('firmware-message','连接中断，正在检查当前固件');finish();};
  request.send(file);
});
refresh();
setInterval(()=>{if(!document.hidden) {refresh();if(scanning) readScan();}},1500);
