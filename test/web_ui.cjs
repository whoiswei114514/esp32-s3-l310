/* 离线 WebUI 验证：本机只监听 >=10000 的端口，不连接 ESP32 或真实打印机。 */
'use strict';
const assert=require('node:assert/strict');
const fs=require('node:fs');
const path=require('node:path');
const http=require('node:http');
const crypto=require('node:crypto');
const {chromium}=require(process.env.PLAYWRIGHT_MODULE||'playwright');
const project=path.resolve(__dirname,'..');
const output=path.resolve(process.argv[2]||path.join(project,'test','screenshots'));
const port=Number(process.env.TEST_WEB_PORT||18084);
assert(port>=10000 && port<=65535);
fs.mkdirSync(output,{recursive:true});
const token='0123456789abcdef';
let status={
  token,network:{ssid:'L310-Direct-A1B2',ip:'192.168.4.1',channel:1,rawPort:9100,webPort:18080,stations:1,ready:true},
  printer:{hostReady:true,connected:true,ready:true,fault:false,idTruncated:false,model:'L310 Series',vid:'04B8',pid:'TEST',interface:0,protocol:2,maxPacket:64,outEndpoint:'0x01',inEndpoint:'0x82',deviceId:'MFG:EPSON;MDL:L310 Series;CMD:ESCPR;',error:'',status:{fresh:true,unsupported:false,paperEmpty:false,selected:true,noError:true,raw:'0x18'}},
  job:{id:2,phase:'forwarded',source:'tcp',peer:'192.168.4.2',reason:'USB 已确认接收；纸面完成状态未知',received:12582912,forwarded:12582912,queued:0,capacity:131072,active:false,recoveryRequired:false},
  maintenance:{enabled:true,filesystemReady:true,templateReady:true,uploading:false,idleHours:72,idleMs:90540000,remainingMs:168660000,templateBytes:24612,sha256:'f41ae4bc849d41e6aad5a384a869ed3e6ce3b6d89f1a0c68b7c641cbcdce3410',message:'维护模板就绪'},
  history:[{id:2,source:'tcp',peer:'192.168.4.2',received:12582912,forwarded:12582912,phase:'forwarded',reason:'USB 已确认接收；纸面完成状态未知'},{id:1,source:'maintenance',peer:'闲置维护',received:24612,forwarded:24612,phase:'forwarded',reason:'USB 已确认接收；纸面完成状态未知'}],
  logs:[{ms:90540000,level:'INFO',text:'Job #2 forwarded: USB 已确认接收；纸面完成状态未知'},{ms:90535000,level:'INFO',text:'RAW job #2 TCP EOF; draining USB'},{ms:90510000,level:'INFO',text:'RAW job #2 from 192.168.4.2'},{ms:4200,level:'INFO',text:'Printer status=0x18 paperEmpty=0 selected=1 noError=1'},{ms:3100,level:'INFO',text:'Printer interface=0 protocol=2 OUT=0x01 IN=0x82 MPS=64'}],
  system:{storageBusy:false,configPending:false,totalJobs:2,totalFailures:0,uptimeMs:90542000,arduino:'2.0.17',idf:'v4.4.7',flashBytes:16777216,psramBytes:8388608,internalFree:156400}
};
let actions=[];
let storedApPassword='12345678';
let browserPrintBytes=0;
let nativePrintBytes=0;
let logExportFailure=false;
let acceptDialogs=true;
let quietNonce='';
let mockQuietPrint=false;
const logExportFixture=Buffer.from([
  JSON.stringify({type:'export',firmware:'0.7.2-rolling-logs',capacityBytes:1048576}),
  JSON.stringify({type:'event',boot:3,sequence:1,uptimeMs:1040,level:'INFO',message:'Boot resetReason=1'}),
  JSON.stringify({type:'event',boot:3,sequence:2,uptimeMs:2000,level:'WARN',message:'USB disconnected'})
].join('\n')+'\n');
const nativePrintFixture=Buffer.concat([Buffer.from([0,27,64]),Buffer.from(Array.from({length:4096},(_,i)=>i&255))]);
const firmwareFixture=Buffer.alloc(2048);
firmwareFixture[0]=0xe9;firmwareFixture[1]=5;firmwareFixture[12]=9;firmwareFixture[23]=1;
firmwareFixture.writeUInt32LE(1024,28);firmwareFixture.writeUInt32LE(0xabcd5432,32);
firmwareFixture.write('L310-S3-OTA1',288,'ascii');
for(const [offset,value] of [[304,0x300000],[308,0x310000],[312,0x1f0000],[316,0x500000]]) firmwareFixture.writeUInt32LE(value,offset);
const files={'/':'index.html','/app.css':'app.css','/app.js':'app.js','/icons.js':'icons.js','/pattern.png':'pattern.png','/photo-test.png':'pattern.png','/print.js':'print.js','/urf.js':'urf.js'};
const types={'.html':'text/html; charset=utf-8','.css':'text/css; charset=utf-8','.js':'application/javascript; charset=utf-8','.png':'image/png'};
const server=http.createServer(async(req,res)=>{
  const uri=new URL(req.url,`http://127.0.0.1:${port}`).pathname;
  const json=(body,code=200)=>{res.writeHead(code,{'Content-Type':'application/json','Cache-Control':'no-store'});res.end(JSON.stringify(body));};
  if(uri==='/api/status') return json(status);
  if(uri==='/api/logs/export') {
    if(req.headers['x-l310-token']!==token) return json({message:'token required'},403);
    if(logExportFailure) return json({message:'日志不可用'},503);
    res.writeHead(200,{'Content-Type':'application/x-ndjson','Content-Disposition':'attachment; filename="l310-logs.ndjson"'});
    return res.end(logExportFixture);
  }
  if(uri==='/api/wifi/scan' && req.method==='GET') return json({scanning:false,error:'',networks:[{ssid:'Lab-WiFi',rssi:-48,channel:6,secure:true},{ssid:'Open-Lab',rssi:-60,channel:1,secure:false}]});
  if(uri==='/api/probe') {
    res.writeHead(200,{'Content-Type':'application/json','Content-Disposition':'attachment; filename="l310-probe.json"'});
    return res.end(JSON.stringify(status.probe||{enabled:false}));
  }
  if(req.method==='POST') {
    if(req.headers['x-l310-token']!==token) return json({message:'token required'},403);
    const chunks=[];for await(const chunk of req) chunks.push(chunk);
    const body=Buffer.concat(chunks);
    if(uri==='/api/maintenance/template') {
      assert.equal(req.headers['content-type'],'application/octet-stream');
      status.maintenance.templateReady=true;status.maintenance.templateBytes=body.length;
      status.maintenance.sha256=crypto.createHash('sha256').update(body).digest('hex');
      actions.push({uri,bytes:body.length});return json({message:'L310 维护模板已保存'});
    }
    if(uri==='/api/firmware') {
      if(req.headers['x-l310-password']!==storedApPassword) return json({message:'热点密码错误'},403);
      assert.equal(req.headers['content-type'],'application/octet-stream');
      assert(body.equals(firmwareFixture));
      actions.push({uri,bytes:body.length,sha256:crypto.createHash('sha256').update(body).digest('hex')});
      [status.ota.runningSlot,status.ota.updateSlot]=[status.ota.updateSlot,status.ota.runningSlot];
      return json({message:'固件已校验，设备即将重启'});
    }
    const input=JSON.parse(body.toString());actions.push({uri,input});
    if(uri==='/api/quiet/schedule') {
      status.quietHours={...status.quietHours,days:input.days,enabled:input.enabled,quietStart:'23:00',quietEnd:'30:00'};
      return json({message:'已保存'});
    }
    if(uri==='/api/renderer/ink') {
      status.printing.ink=input.ink;
      return json({message:'已保存'});
    }
    if(uri==='/api/quiet/challenge') {
      if(!status.job.active || status.job.phase!=='held' || status.job.id!==input.id) return json({message:'Task changed'},409);
      quietNonce=crypto.randomBytes(8).toString('hex');
      return json({id:input.id,nonce:quietNonce,expiresInMs:60000});
    }
    if(uri==='/api/quiet/confirm') {
      if(status.job.id!==input.id || status.job.phase!=='held' || !quietNonce ||
         input.nonce!==quietNonce || input.confirmed!==true) return json({message:'Challenge expired'},409);
      quietNonce='';status.job.phase='receiving';status.job.quietConfirmed=true;
      return json({message:'已放行当前任务'});
    }
    if(uri==='/api/debug') {
      if(input.command==='snapshot') return json({firmware:status.system.firmware,time:status.quietHours,job:status.job});
      if(input.command==='time-preview') {
        if(!Number.isInteger(input.hour)||input.hour<0||input.hour>23||!Number.isInteger(input.minute)||input.minute<0||input.minute>59) return json({message:'Invalid time'},400);
        const minute=input.hour*60+input.minute;
        return json({previewOnly:true,requiresConfirmation:minute>=60 && minute<480});
      }
      if(input.command==='time-sync') return json({message:'已请求联网校时'},202);
      return json({message:'Unknown command'},400);
    }
    if(uri==='/api/maintenance') {status.maintenance.enabled=input.enabled;status.maintenance.idleHours=input.idleHours;}
    if(uri==='/api/logging') {
      if(!Number.isInteger(input.level)||input.level<0||input.level>4||typeof input.enabled!=='boolean') return json({message:'Invalid log configuration'},400);
      status.logging.level=input.level;status.logging.enabled=input.enabled;
      status.logging.settingsPending=Boolean(status.job.active);
    }
    if(uri==='/api/network') {
      if(input.password && !/^[\x20-\x7e]{8,63}$/.test(input.password)) return json({message:'Invalid password'},400);
      status.network.ssid=input.ssid;status.network.channel=input.channel;
      if(input.password) storedApPassword=input.password;
    }
    if(uri==='/api/wifi') {
      const previous=status.network.sta;
      status.network.sta={...previous,enabled:input.enabled,open:input.open,ssid:input.ssid,configured:true,hasPassword:input.password?true:previous.hasPassword,connected:input.enabled,phase:input.enabled?'connected':'disabled',ip:input.enabled?'192.168.31.101':''};
    }
    if(uri==='/api/photo/rearm') {status.photo.attempted=false;status.photo.passed=false;status.photo.reviewed=false;status.photo.phase='waiting';status.photo.received=status.photo.forwarded=0;}
    if(uri==='/api/photo/confirm') {status.photo.passed=input.passed;status.photo.reviewed=true;status.photo.phase=input.passed?'passed':'failed';}
    if(uri==='/api/cancel') {status.job.active=false;status.job.phase='canceled';status.job.recoveryRequired=true;status.job.reason='用户停止转发；已送出的数据无法撤回';}
    if(uri==='/api/resume') status.job.recoveryRequired=false;
    return json({message:'设置已保存'});
  }
  if(files[uri]) {
    const file=path.join(project,'web',files[uri]);
    res.writeHead(200,{'Content-Type':types[path.extname(file)],'Content-Security-Policy':"default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' blob:; connect-src 'self' http://127.0.0.1:18631; base-uri 'none'; frame-ancestors 'none'"});
    return res.end(fs.readFileSync(file));
  }
  res.writeHead(404);res.end();
});
let browser;
(async()=>{
  await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(port,'127.0.0.1',resolve);});
  const executable=process.env.TEST_BROWSER_PATH;
  browser=await chromium.launch({headless:true,...(executable?{executablePath:executable}:{}),args:['--disable-background-networking','--disable-component-update','--no-first-run','--disable-sync']});
  const page=await browser.newPage({viewport:{width:1440,height:900},deviceScaleFactor:1});
  const errors=[];
  page.on('pageerror',error=>errors.push(error.message));
  page.on('dialog',dialog=>acceptDialogs?dialog.accept():dialog.dismiss());
  await page.route('**/*',async route=>{
    const url=new URL(route.request().url());
    if(url.hostname==='127.0.0.1' && Number(url.port)===18631 && url.pathname==='/ipp/print') {
      const bytes=route.request().postDataBuffer();
      if(bytes) {
        let at=8,format='',peer='';
        while(at<bytes.length) {
          const tag=bytes[at++];
          if(tag===3) break;
          if(tag<16) continue;
          const nameLength=bytes.readUInt16BE(at);at+=2;
          const name=bytes.subarray(at,at+nameLength).toString();at+=nameLength;
          const valueLength=bytes.readUInt16BE(at);at+=2;
          if(name==='document-format') format=bytes.subarray(at,at+valueLength).toString();
          if(name==='requesting-user-name') peer=bytes.subarray(at,at+valueLength).toString();
          at+=valueLength;
        }
        if(format==='application/vnd.cups-raw') {
          assert(bytes.subarray(at).equals(nativePrintFixture));
          nativePrintBytes=bytes.length-at;
        } else {
          browserPrintBytes=bytes.length;
          assert.equal(format,'image/urf');
          assert.equal(bytes.subarray(at,at+7).toString(),'UNIRAST');
          assert.equal(bytes.readUInt32BE(at+24),2480);
          assert.equal(bytes.readUInt32BE(at+28),3508);
        }
        if(mockQuietPrint) {
          assert.match(peer,/^WebUI-[0-9a-f]{16}$/);
          status.job={...status.job,id:901,peer,source:'ipp',phase:'held',active:true,received:0,forwarded:0,quietConfirmed:false};
          const deadline=Date.now()+15000;
          while(status.job.phase==='held' && Date.now()<deadline) await new Promise(resolve=>setTimeout(resolve,50));
          assert.equal(status.job.phase,'receiving');
          assert.equal(status.job.quietConfirmed,true);
          status.job.active=false;status.job.phase='forwarded';
        }
      }
      return route.fulfill({status:200,headers:{'Content-Type':'application/ipp','Access-Control-Allow-Origin':`http://127.0.0.1:${port}`},body:Buffer.from([2,0,0,0,0,0,0,1,3])});
    }
    if(url.hostname!=='127.0.0.1'||Number(url.port)!==port) return route.abort();
    return route.continue();
  });
  await page.goto(`http://127.0.0.1:${port}`,{waitUntil:'networkidle'});
  await page.waitForFunction(()=>document.getElementById('ap-name').textContent==='L310-Direct-A1B2');
  assert.equal(await page.locator('#raw-port').textContent(),'9100');
  assert.equal(await page.locator('#web-port').textContent(),'18080');
  await page.screenshot({path:path.join(output,'webui-desktop.png'),fullPage:true});
  const overflow=[];
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    for(const view of ['jobs','network','maintenance','logs']) {
      await page.locator(`[data-view="${view}"]`).click();
      await page.waitForTimeout(80);
      const result=await page.evaluate(()=>{
        const problems=[];
        if(document.documentElement.scrollWidth>innerWidth+1) problems.push('document overflow');
        document.querySelectorAll('button').forEach(button=>{
          if(!button.getClientRects().length) return;
          if(button.scrollWidth>button.clientWidth+2) problems.push(`button overflow ${button.id||button.textContent}`);
        });
        return problems;
      });
      overflow.push(...result.map(text=>`${width}/${view}: ${text}`));
      if(width===390&&view==='maintenance') await page.screenshot({path:path.join(output,'webui-mobile.png'),fullPage:true});
      if(width===1440&&view==='maintenance') await page.screenshot({path:path.join(output,'webui-maintenance.png'),fullPage:true});
    }
  }
  assert.deepEqual(overflow,[]);
  await page.setViewportSize({width:1440,height:900});
  await page.locator('[data-view="maintenance"]').click();
  assert.equal(await page.locator('.pattern img').evaluate(image=>image.naturalWidth),96);
  await page.locator('#idle-hours').fill('96');
  await page.locator('#maintenance-enabled').uncheck();
  await page.locator('#save-maintenance').click();
  await page.waitForFunction(()=>document.getElementById('next-maintenance').textContent==='已关闭');
  assert.deepEqual(actions.at(-1).input,{enabled:false,idleHours:96});
  await page.locator('#template-file').setInputFiles({name:'maintenance.prn',mimeType:'application/octet-stream',buffer:Buffer.from([27,64,27,40,67,0,1,2,3,4])});
  await page.locator('#upload-template').click();
  await page.waitForFunction(()=>document.getElementById('template-size').textContent==='10 B');
  assert.equal(actions.at(-1).bytes,10);
  await page.locator('[data-view="network"]').click();
  await page.locator('#ssid').fill('L310-Test-Hotspot');
  await page.locator('#channel').selectOption('6');
  await page.locator('#save-network').click();
  await page.waitForFunction(()=>document.getElementById('ap-name').textContent==='L310-Test-Hotspot');
  assert.deepEqual(actions.at(-1).input,{ssid:'L310-Test-Hotspot',channel:6,password:''});
  assert.equal(storedApPassword,'12345678');
  await page.locator('#ap-password').fill('87654321');
  await page.locator('#show-password').check();
  assert.equal(await page.locator('#ap-password').getAttribute('type'),'text');
  await page.locator('#save-network').click();
  await page.waitForFunction(()=>document.getElementById('ap-password').value==='');
  assert.equal(storedApPassword,'87654321');
  assert.equal(await page.locator('#ap-password').getAttribute('type'),'password');
  assert.equal(JSON.stringify(status).includes('87654321'),false);
  const previousActionCount=actions.length;
  await page.locator('#ap-password').fill('1234567\u00e9');
  await page.locator('#save-network').click();
  await page.waitForTimeout(100);
  assert.equal(actions.length,previousActionCount);
  await page.locator('#ap-password').fill('');
  status.network.ssid='<img src=x>';
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>document.getElementById('ap-name').textContent==='<img src=x>');
  assert.equal(await page.locator('#ap-name img').count(),0);
  status.job.active=true;status.job.phase='receiving';
  await page.locator('[data-view="jobs"]').click();
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('cancel').disabled);
  await page.locator('#cancel').click();
  await page.waitForFunction(()=>!document.getElementById('recovery-alert').hidden);
  await page.locator('#resume').click();
  await page.waitForFunction(()=>document.getElementById('recovery-alert').hidden);
  status.system.photoTest=true;status.system.firmware='0.5.0-photo-test-360';status.network.rawPort=19100;
  status.network.sta={enabled:false,configured:false,connected:false,phase:'disabled',ssid:'',ip:'',gateway:'',rssi:0,retryMs:0,disconnectReason:0,hasPassword:false,open:false};
  status.photo={phase:'waiting',fileReady:true,busy:false,attempted:false,passed:false,reviewed:false,attempts:0,image:'test-pattern.png',imageSha256:'a'.repeat(64),imageWidth:832,imageHeight:1216,dpiX:360,dpiY:360,imageWidthMm:201.064766,imageHeightMm:293.863889,rawBytes:10843447,compressedBytes:6049319,filesystemFree:7000000,workspaceBytes:51984,checkedBytes:10843447,received:0,forwarded:0,message:'Waiting for L310'};
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('view-photo').hidden);
  await page.waitForFunction(()=>document.getElementById('photo-preview').naturalWidth===96);
  assert.equal(await page.locator('#photo-preview').evaluate(image=>image.naturalWidth),96);
  assert.equal(await page.locator('[data-view="maintenance"]').isVisible(),false);
  assert.equal(await page.locator('#raw-port').textContent(),'19100');
  const photoOverflow=[];
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    for(const view of ['photo','network','jobs','logs']) {
      await page.locator(`[data-view="${view}"]`).click();
      const failures=await page.evaluate(()=>{
        const result=[];
        if(document.documentElement.scrollWidth>innerWidth+1) result.push('document overflow');
        document.querySelectorAll('button').forEach(button=>{
          if(button.getClientRects().length && button.scrollWidth>button.clientWidth+2) result.push(`button ${button.id}`);
        });
        return result;
      });
      photoOverflow.push(...failures.map(text=>`${width}/${view}: ${text}`));
      if((width===1440||width===390) && (view==='photo'||view==='network')) await page.screenshot({path:path.join(output,`photo-${view}-${width}.png`),fullPage:true});
    }
  }
  assert.deepEqual(photoOverflow,[]);
  await page.setViewportSize({width:1440,height:900});
  status.system.production=true;status.system.photoTest=false;
  status.system.firmware='0.7.2-rolling-logs';status.network.ssid='L310-Direct-B877';
  status.network.ippPort=18631;status.network.rawPort=9100;
  status.network.sta={...status.network.sta,configured:true,enabled:true,connected:true,
    phase:'connected',ssid:'Lab-Network-With-Long-SSID-1234',ip:'192.168.31.112',hasPassword:true,open:false};
  status.printing={ready:true,outputDpi:360,ink:[100,100,100]};
  status.ota={available:true,version:'0.7.2-rolling-logs',product:'L310-S3-OTA1',runningSlot:'app0',updateSlot:'app1',maxBytes:3145728};
  status.logging={ready:true,enabled:true,level:2,capacityBytes:1048576,usedBytes:12345,pendingRecords:0,dropped:0,settingsPending:false,error:'',exporting:false};
  status.quietHours={trusted:true,quiet:true,blocked:true,state:'synced',timezone:'Asia/Shanghai',
    quietStart:'01:00',quietEnd:'08:00',localTime:'2026-11-10 01:30:00',queueStorage:'sender'};
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('image-print').hidden);
  assert.equal(await page.locator('[data-view="photo"]').isVisible(),false);
  assert.equal(await page.locator('#quiet-badge').textContent(),'限制中');
  await page.locator('#weekly-settings summary').click();
  const boxes=page.locator('#week-days input');
  assert.equal(await page.locator('#week-days input:checked').count(),5);
  for(let i=0;i<4;i++) await boxes.nth(i).uncheck();
  await page.locator('#week-start').fill('23:00');
  await page.locator('#week-end').fill('30：00');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/status')),page.locator('#refresh').click()]);
  assert.equal(await page.locator('#week-preview').textContent(),'次日 06:00');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/quiet/schedule')),page.locator('#week-save').click()]);
  assert.deepEqual(actions.at(-1).input,{days:16,start:1380,end:1800,enabled:true});
  await page.locator('#ink-settings summary').click();
  await page.locator('#inks input').first().fill('95');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/renderer/ink')),page.locator('#ink-save').click()]);
  assert.deepEqual(status.printing.ink,[95,100,100]);
  await page.locator('#ink-settings summary').click();
  await page.locator('#week-save').blur();
  Object.assign(status.quietHours,{days:31,quietStart:'01:00',quietEnd:'08:00'});
  status.job={...status.job,id:900,phase:'held',active:true,peer:'192.168.31.90',source:'tcp',received:0,forwarded:0};
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('held-actions').hidden);
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),true);
    assert.equal(await page.locator('#confirm-held').evaluate(e=>e.scrollWidth<=e.clientWidth+2),true);
    if(width===1440 || width===390) await page.screenshot({path:path.join(output,`quiet-held-${width}.png`),fullPage:true});
  }
  await page.setViewportSize({width:1440,height:900});
  acceptDialogs=false;
  const challengeWait=page.waitForResponse(r=>r.url().endsWith('/api/quiet/challenge'));
  await page.locator('#confirm-held').click();await challengeWait;
  await page.waitForTimeout(100);
  assert.equal(status.job.phase,'held');
  acceptDialogs=true;
  await page.locator('#confirm-held').click();
  await page.waitForFunction(()=>document.getElementById('job-badge').textContent==='接收中');
  assert.equal(status.job.quietConfirmed,true);
  assert.equal(actions.at(-1).input.id,900);
  assert.equal(actions.at(-1).input.confirmed,true);
  status.job.active=false;status.job.phase='forwarded';
  await page.locator('#refresh').click();
  await page.locator('[data-view="logs"]').click();
  await page.locator('#debug-command').selectOption('time-preview');
  for(const [hour,minute,required] of [[0,59,false],[1,0,true],[7,59,true],[8,0,false]]) {
    await page.locator('#debug-hour').fill(String(hour));await page.locator('#debug-minute').fill(String(minute));
    await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/debug')),page.locator('#run-debug').click()]);
    const result=JSON.parse(await page.locator('#debug-result').textContent());
    assert.equal(result.previewOnly,true);assert.equal(result.requiresConfirmation,required);
    assert.equal(status.quietHours.localTime,'2026-11-10 01:30:00');
  }
  await page.locator('#debug-command').selectOption('time-sync');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/debug')),page.locator('#run-debug').click()]);
  await page.waitForFunction(()=>document.getElementById('debug-result').textContent.includes('已请求联网校时'));
  assert.equal(await page.locator('#log-settings-panel').isVisible(),true);
  assert.equal(await page.locator('#log-capacity').textContent(),'1.00 MiB');
  await page.locator('#log-level').selectOption('4');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/logging') && r.request().method()==='POST'),page.locator('#save-logs').click()]);
  assert.deepEqual(actions.at(-1).input,{level:4,enabled:true});
  const logDownloadWait=page.waitForEvent('download');
  await page.locator('#export-logs').click();
  const logDownload=await logDownloadWait;
  assert.match(logDownload.suggestedFilename(),/^l310-logs-.*\.ndjson$/);
  assert(fs.readFileSync(await logDownload.path()).equals(logExportFixture));
  logExportFailure=true;
  await page.locator('#export-logs').click();
  await page.waitForFunction(()=>document.getElementById('toast').textContent==='日志不可用');
  await page.waitForFunction(()=>!document.getElementById('export-logs').disabled);
  logExportFailure=false;
  status.job.active=true;status.job.phase='receiving';
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>document.getElementById('job-badge').textContent==='接收中');
  assert.equal(await page.locator('#save-logs').isDisabled(),false);
  await page.locator('#log-level').selectOption('1');
  await Promise.all([page.waitForResponse(r=>r.url().endsWith('/api/logging') && r.request().method()==='POST'),page.locator('#save-logs').click()]);
  await page.waitForFunction(()=>document.getElementById('log-state').textContent==='待保存');
  status.job.active=false;status.job.phase='forwarded';status.logging.settingsPending=false;
  status.logging.dropped=3;status.logging.pendingRecords=2;
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>document.getElementById('log-state').textContent==='记录中');
  assert.equal(await page.locator('#log-dropped').textContent(),'3');
  assert.equal(await page.locator('#log-pending').textContent(),'2');
  await page.evaluate(()=>document.getElementById('toast').hidden=true);
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),true);
    assert.deepEqual(await page.evaluate(()=>Array.from(document.querySelectorAll('#view-logs button')).filter(b=>b.scrollWidth>b.clientWidth+2).map(b=>b.id)),[]);
    if(width===1440||width===390) await page.screenshot({path:path.join(output,`production-logs-${width}.png`),fullPage:true});
  }
  await page.setViewportSize({width:1440,height:900});
  await page.locator('[data-view="network"]').click();
  assert.equal(await page.locator('#firmware-settings').isVisible(),true);
  assert.equal(await page.locator('#firmware-badge').textContent(),'OTA 已就绪');
  assert.equal(await page.locator('#upgrade-firmware').isDisabled(),true);
  for(const [name,offset] of [['wrong-chip',12],['wrong-layout',312],['wrong-product',288]]) {
    const invalidFirmware=Buffer.from(firmwareFixture);invalidFirmware[offset]^=1;
    await page.locator('#firmware-file').setInputFiles({name:`${name}.bin`,mimeType:'application/octet-stream',buffer:invalidFirmware});
    await page.waitForFunction(()=>document.getElementById('firmware-message').textContent.includes('不是兼容'));
    assert.equal(await page.locator('#upgrade-firmware').isDisabled(),true);
  }
  await page.locator('#firmware-password').fill('12345678');
  assert.equal(await page.locator('#upgrade-firmware').isDisabled(),true);
  await page.locator('#firmware-file').setInputFiles({name:'L310-test.bin',mimeType:'application/octet-stream',buffer:firmwareFixture});
  await page.waitForFunction(()=>!document.getElementById('upgrade-firmware').disabled);
  await page.locator('#upgrade-firmware').click();
  await page.waitForFunction(()=>document.getElementById('firmware-message').textContent==='热点密码错误');
  assert.equal(status.ota.runningSlot,'app0');
  await page.locator('#firmware-password').fill('87654321');
  await page.locator('#upgrade-firmware').click();
  await page.waitForFunction(()=>document.getElementById('firmware-message').textContent.includes('固件已校验'));
  assert.equal(status.ota.runningSlot,'app1');
  assert.equal(actions.at(-1).bytes,firmwareFixture.length);
  assert.equal(await page.locator('#firmware-password').inputValue(),'');
  status.job.active=true;status.job.phase='receiving';
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>document.getElementById('firmware-file').disabled);
  assert.equal(await page.locator('#upgrade-firmware').isDisabled(),true);
  status.job.active=false;status.job.phase='forwarded';
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('firmware-file').disabled);
  await page.locator('[data-view="jobs"]').click();
  await page.locator('#print-file').setInputFiles(path.join(project,'web','pattern.png'));
  await page.waitForFunction(()=>document.getElementById('print-preview').naturalWidth===96);
  await page.waitForFunction(()=>!document.getElementById('print-image').disabled);
  await page.locator('#print-image').click();
  await page.waitForFunction(()=>document.getElementById('print-message').textContent.includes('USB 已接收'));
  assert(browserPrintBytes>200);
  await page.locator('#print-file').setInputFiles({name:'native-driver.prn',mimeType:'application/octet-stream',buffer:nativePrintFixture});
  await page.waitForFunction(()=>document.getElementById('print-mode').textContent==='原始数据 · 直通');
  assert.equal(await page.locator('#print-colour').isDisabled(),true);
  assert.equal(await page.locator('#print-copies').isDisabled(),true);
  assert.equal(await page.locator('#print-copies').inputValue(),'1');
  await page.locator('#print-image').click();
  await page.waitForFunction(()=>document.getElementById('print-message').textContent.includes('USB 已接收'));
  assert.equal(nativePrintBytes,nativePrintFixture.length);
  mockQuietPrint=true;
  await page.locator('#print-image').click();
  await page.waitForFunction(()=>document.getElementById('print-message').textContent.includes('USB 已接收'));
  assert.equal(status.job.id,901);
  assert.equal(status.job.quietConfirmed,true);
  mockQuietPrint=false;
  await page.locator('#print-file').setInputFiles({name:'mislabeled.prn',mimeType:'application/octet-stream',buffer:Buffer.from('%PDF-1.7\n\x1b@')});
  await page.waitForFunction(()=>document.getElementById('print-message').textContent==='不是原始打印数据');
  assert.equal(await page.locator('#print-image').isDisabled(),true);
  await page.locator('#print-file').setInputFiles(path.join(project,'web','pattern.png'));
  await page.waitForFunction(()=>!document.getElementById('print-image').disabled);
  await page.evaluate(()=>document.getElementById('toast').hidden=true);
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    for(const view of ['jobs','network','maintenance','logs']) {
      await page.locator(`[data-view="${view}"]`).click();
      assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),true);
      if((width===1440||width===390) && (view==='jobs'||view==='network')) await page.screenshot({path:path.join(output,`production-${view}-${width}.png`),fullPage:true});
    }
  }
  await page.setViewportSize({width:1440,height:900});
  await page.locator('[data-view="network"]').click();
  await page.locator('#wifi-enabled').check();
  await page.locator('#wifi-scan').click();
  await page.waitForFunction(()=>document.getElementById('wifi-choice').options.length===3);
  await page.locator('#wifi-choice').selectOption('Lab-WiFi');
  await page.locator('#wifi-password').fill('WifiTest876');
  await page.locator('#wifi-show-password').check();
  assert.equal(await page.locator('#wifi-password').getAttribute('type'),'text');
  await page.locator('#save-wifi').click();
  await page.waitForFunction(()=>document.getElementById('lan-ip').textContent==='192.168.31.101');
  assert.deepEqual(actions.at(-1).input,{ssid:'Lab-WiFi',password:'WifiTest876',enabled:true,open:false});
  assert.equal(await page.locator('#wifi-password').inputValue(),'');
  assert.equal(JSON.stringify(status).includes('WifiTest876'),false);
  status.system.production=false;status.system.photoTest=true;
  delete status.logging;
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('view-photo').hidden);
  await page.locator('[data-view="photo"]').click();
  assert.equal(await page.locator('#photo-rearm').isDisabled(),true);
  status.photo.attempted=true;status.photo.attempts=1;status.photo.phase='review';status.photo.received=status.photo.forwarded=status.photo.rawBytes;
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('photo-pass').disabled);
  await page.locator('#photo-pass').click();
  await page.waitForFunction(()=>document.getElementById('photo-badge').textContent==='纸面通过');
  assert.deepEqual(actions.at(-1).input,{passed:true});
  await page.locator('#photo-rearm').click();
  await page.waitForFunction(()=>document.getElementById('photo-latch').textContent==='一次');
  status.network.ip='172.30.4.1';
  await page.locator('[data-view="network"]').click();
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>document.getElementById('network-ap-ip').textContent==='172.30.4.1');
  status.system.probeOnly=true;status.system.photoTest=false;status.system.production=false;status.system.firmware='0.3.0-probe';status.network.rawPort=null;
  delete status.network.sta;
  status.network.ssid='L310-Direct-B877';
  status.printer.connected=false;status.printer.ready=false;
  status.probe={enabled:true,hasReport:true,connected:false,seenThisBoot:false,storageReady:true,saved:true,sequence:3,error:'',report:{
    vid:0x04b8,pid:0x0001,manufacturer:'EPSON',product:'L310 Series',serial:'TEST-ONLY',
    speed:'full/12Mbps',activeConfiguration:1,commands:'TEST',deviceId:'MFG:EPSON;MDL:L310 Series;CMD:TEST;',
    idTruncated:false,configurationTruncated:false,descriptorMalformed:false,entriesTruncated:false,
    deviceDescriptorHex:'00'.repeat(18),configurationHex:'00'.repeat(1024),rawDeviceIdHex:'00'.repeat(1024),
    interfaces:[{number:0,alternate:0,class:7,subclass:1,protocol:3,endpoints:2}],
    endpoints:[{interface:0,alternate:0,address:1,direction:'OUT',type:2,maxPacket:64},{interface:0,alternate:0,address:0x82,direction:'IN',type:2,maxPacket:64}]
  }};
  await page.locator('#refresh').click();
  await page.waitForFunction(()=>!document.getElementById('view-probe').hidden);
  await page.evaluate(()=>document.getElementById('toast').hidden=true);
  assert.equal(await page.locator('[data-view="jobs"]').isVisible(),false);
  assert.equal(await page.locator('[data-view="maintenance"]').isVisible(),false);
  assert.equal(await page.locator('#probe-storage').textContent(),'已保存');
  assert.equal(await page.locator('#raw-port').textContent(),'已关闭');
  assert.equal(await page.locator('#probe-endpoints tr').count(),2);
  for(const [width,height] of [[1440,900],[768,1024],[390,844],[320,700]]) {
    await page.setViewportSize({width,height});
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),true);
    if(width===1440||width===390) await page.screenshot({path:path.join(output,`probe-${width}.png`),fullPage:true});
  }
  const downloadWait=page.waitForEvent('download');
  await page.locator('#export-probe').click();
  assert.equal((await downloadWait).suggestedFilename(),'l310-probe.json');
  assert.deepEqual(errors,[]);
  const summary={screenshots:fs.readdirSync(output).filter(name=>name.endsWith('.png')).length,viewports:4,views:6,overflow:0,pageErrors:errors,actions:actions.length,browserPrintBytes,nativePrintBytes,checks:['offline assets','72h default','maintenance settings','RAW template upload','network settings','WPA2 password change and secrecy','password visibility','password validation','XSS text escaping','cancel/resume','photo preview','photo mode maintenance isolation','production mode','browser image raster generation','native PRN byte equality and fixed copies','mislabeled PDF rejection','OTA chip/layout guard','OTA current AP password authentication','OTA binary upload and slot display','OTA password clearing and print exclusion','Wi-Fi scan and provisioning','STA password secrecy','LAN print address','subnet fallback address','paper confirmation','explicit photo rearm','probe mode','probe flash history display','probe report export','rolling log settings during printing','log export bytes and token','log export error recovery','log capacity and drop indicators','log desktop/mobile layout'],backend:'mock only; no ESP32 or printer was contacted'};
  summary.checks.push('quiet-hours panel and four viewport layouts','declined secondary confirmation keeps queue held',
    'single-job challenge and confirmation','debug preview 00:59/01:00/07:59/08:00 without clock mutation',
    'debug resync','browser native request identity matched before automatic secondary confirmation');
  fs.writeFileSync(path.join(output,'web-tests.json'),JSON.stringify(summary,null,2));
  console.log(JSON.stringify(summary,null,2));
})().catch(error=>{console.error(error);process.exitCode=1;}).finally(async()=>{
  if(browser) await browser.close();
  await new Promise(resolve=>server.close(resolve));
});
