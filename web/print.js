import {urfFileHeader,urfPageHeader,UrfLineEncoder} from './urf.js';

const $=id=>document.getElementById(id);
const encoder=new TextEncoder();
let status=null;
let image=null;
let nativeFile=null;
let busy=false;
let previewUrl='';
let selection=0;
let pendingPrompt=false;
let waitingId=0;
let expectedPeer='';

function controls() {
  $('print-image').disabled=busy || (!image && !nativeFile) || !status?.printing?.ready ||
    !status.printer.ready || status.printer.fault || status.job.active ||
    status.job.recoveryRequired || status.system.storageBusy || status.system.networkBusy || status.system.configPending;
  ['print-file','print-colour','print-copies'].forEach(id=>$(id).disabled=busy);
  if(nativeFile) ['print-colour','print-copies'].forEach(id=>$(id).disabled=true);
}
window.addEventListener('l310-status',event=>{
  status=event.detail;controls();
  if(busy && pendingPrompt && status.job.active && status.job.phase==='held' &&
     status.job.source==='ipp' && status.job.peer===expectedPeer && status.job.id!==waitingId) {
    waitingId=status.job.id;pendingPrompt=false;
    $('print-message').textContent='排队待确认';
    window.l310ConfirmHeld?.();
  }
});

$('print-file').addEventListener('change',async()=>{
  const number=++selection;
  if(image) image.close();
  image=null;
  nativeFile=null;
  $('print-mode').textContent='A4 · 360 DPI';
  if(previewUrl) URL.revokeObjectURL(previewUrl);
  previewUrl='';
  $('print-preview').hidden=true;
  $('print-preview-empty').hidden=false;
  controls();
  const file=$('print-file').files[0];
  if(!file) return;
  try {
    if(/\.prn$/i.test(file.name)) {
      if(!file.size || file.size>128*1024*1024) throw Error('原始打印文件须为 1 B 至 128 MiB');
      const header=new Uint8Array(await file.slice(0,512).arrayBuffer());
      if(number!==selection) return;
      if(!header.includes(27) || new TextDecoder().decode(header.slice(0,5))==='%PDF-' ||
         (header[0]===137 && header[1]===80 && header[2]===78 && header[3]===71) ||
         (header[0]===255 && header[1]===216)) throw Error('不是原始打印数据');
      nativeFile=file;
      $('print-copies').value='1';
      $('print-mode').textContent='原始数据 · 直通';
      $('print-message').textContent=`${file.name} · ${(file.size/1048576).toFixed(2)} MiB`;
      controls();return;
    }
    if(!['image/png','image/jpeg'].includes(file.type) || file.size>20*1024*1024) throw Error('图片格式或大小不支持');
    const decoded=await createImageBitmap(file);
    if(number!==selection) {decoded.close();return;}
    if(decoded.width*decoded.height>24000000) {decoded.close();throw Error('图片像素过大');}
    image=decoded;
    previewUrl=URL.createObjectURL(file);
    $('print-preview').src=previewUrl;
    $('print-preview').hidden=false;
    $('print-preview-empty').hidden=true;
    $('print-message').textContent=`${decoded.width} × ${decoded.height} px`;
  } catch(error) {$('print-message').textContent=error.message;}
  controls();
});

function requestHeader(fileName,format='image/urf') {
  const values=[2,0,0,2,0,0,0,1,1];
  const u16=value=>values.push(value>>8&255,value&255);
  const attribute=(tag,name,text)=>{
    const n=encoder.encode(name),v=encoder.encode(text);
    values.push(tag);u16(n.length);
    for(const b of n) values.push(b);
    u16(v.length);for(const b of v) values.push(b);
  };
  attribute(0x47,'attributes-charset','utf-8');
  attribute(0x48,'attributes-natural-language','zh-cn');
  attribute(0x45,'printer-uri',`ipp://${location.hostname}:${status.network.ippPort}/ipp/print`);
  attribute(0x42,'requesting-user-name',expectedPeer);
  attribute(0x42,'job-name',fileName.slice(0,60));
  attribute(0x49,'document-format',format);
  values.push(3);
  return new Uint8Array(values);
}

async function prepare(gray,copies) {
  if(nativeFile) return new Blob([requestHeader(nativeFile.name,'application/vnd.cups-raw'),nativeFile],{type:'application/ipp'});
  const width=2480,height=3508,dpi=300;
  const canvas=document.createElement('canvas');
  canvas.width=width;canvas.height=height;
  const ctx=canvas.getContext('2d',{willReadFrequently:true,colorSpace:'srgb'});
  ctx.fillStyle='#fff';ctx.fillRect(0,0,width,height);
  const left=38,right=38,top=205,bottom=38;
  const scale=Math.min((width-left-right)/image.width,(height-top-bottom)/image.height);
  const w=image.width*scale,h=image.height*scale;
  ctx.drawImage(image,left+(width-left-right-w)/2,top+(height-top-bottom-h)/2,w,h);
  const lines=new UrfLineEncoder(width,gray);
  for(let y=0;y<height;y+=32) {
    const rows=Math.min(32,height-y);
    lines.addRows(ctx.getImageData(0,y,width,rows).data,rows);
    $('print-message').textContent=`正在准备 ${Math.round((y+rows)/height*100)}%`;
    await new Promise(resolve=>setTimeout(resolve,0));
  }
  const page=lines.finish();
  canvas.width=canvas.height=1;
  const parts=[requestHeader($('print-file').files[0].name),urfFileHeader(copies)];
  for(let i=0;i<copies;i++) parts.push(urfPageHeader({width,height,dpi,gray}),...page);
  return new Blob(parts,{type:'application/ipp'});
}

$('print-image').addEventListener('click',async()=>{
  if($('print-image').disabled) return;
  const copies=Number($('print-copies').value);
  if(!Number.isInteger(copies) || copies<1 || copies>9) {
    $('print-message').textContent='份数须为 1-9';return;
  }
  busy=true;controls();
  pendingPrompt=true;waitingId=0;
  expectedPeer='WebUI-'+Array.from(crypto.getRandomValues(new Uint32Array(2)),n=>n.toString(16).padStart(8,'0')).join('');
  try {
    const body=await prepare($('print-colour').value==='gray',copies);
    $('print-message').textContent='正在发送打印数据';
    $('print-upload-progress').hidden=false;
    $('print-upload-progress').value=0;
    await new Promise((resolve,reject)=>{
      const request=new XMLHttpRequest();
      request.open('POST',`http://${location.hostname}:${status.network.ippPort}/ipp/print`);
      request.setRequestHeader('Content-Type','application/ipp');
      request.responseType='arraybuffer';
      request.timeout=(status?.quietHours?.maxHoldMs||86400000)+45*60*1000;
      request.upload.onprogress=event=>{
        if(event.lengthComputable) $('print-upload-progress').value=event.loaded/event.total*100;
      };
      request.onload=()=>{
        const bytes=request.response;
        if(request.status!==200 || !bytes || bytes.byteLength<9) return reject(Error('打印响应异常'));
        const code=new DataView(bytes).getUint16(2);
        if(code>=0x100) return reject(Error(`打印未完成（IPP 0x${code.toString(16)}）`));
        resolve();
      };
      request.onerror=request.ontimeout=()=>reject(Error('连接中断；请检查任务状态，不要直接重复发送'));
      request.send(body);
    });
    $('print-message').textContent='USB 已接收，纸面结果待检查';
  } catch(error) {$('print-message').textContent=error.message;}
  finally {busy=false;pendingPrompt=false;$('print-upload-progress').hidden=true;controls();}
});
