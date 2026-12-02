/* Lucide icon data, ISC license. Source: https://github.com/lucide-icons/lucide */
(() => {
  const icons = {
    printer: [['path',{d:'M6 9V3h12v6'}],['path',{d:'M6 18H4a2 2 0 0 1-2-2v-5a2 2 0 0 1 2-2h16a2 2 0 0 1 2 2v5a2 2 0 0 1-2 2h-2'}],['rect',{x:6,y:14,width:12,height:8}]],
    'refresh-cw': [['path',{d:'M3 12a9 9 0 0 1 9-9 9.75 9.75 0 0 1 6.74 2.74L21 8'}],['path',{d:'M21 3v5h-5'}],['path',{d:'M21 12a9 9 0 0 1-9 9 9.75 9.75 0 0 1-6.74-2.74L3 16'}],['path',{d:'M8 16H3v5'}]],
    layers: [['path',{d:'m12 3 10 5-10 5L2 8Z'}],['path',{d:'m2 12 10 5 10-5'}],['path',{d:'m2 16 10 5 10-5'}]],
    wifi: [['path',{d:'M2 8.82a15 15 0 0 1 20 0'}],['path',{d:'M5 12a10 10 0 0 1 14 0'}],['path',{d:'M8.5 15.5a5 5 0 0 1 7 0'}],['line',{x1:12,y1:19,x2:12.01,y2:19}]],
    clock: [['circle',{cx:12,cy:12,r:10}],['polyline',{points:'12 6 12 12 16 14'}]],
    terminal: [['polyline',{points:'4 17 10 11 4 5'}],['line',{x1:12,y1:19,x2:20,y2:19}]],
    save: [['path',{d:'M19 21H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h11l5 5v11a2 2 0 0 1-2 2z'}],['polyline',{points:'17 21 17 13 7 13 7 21'}],['polyline',{points:'7 3 7 8 15 8'}]],
    power: [['path',{d:'M18.36 6.64a9 9 0 1 1-12.73 0'}],['line',{x1:12,y1:2,x2:12,y2:12}]],
    play: [['polygon',{points:'6 3 20 12 6 21 6 3'}]],
    square: [['rect',{x:3,y:3,width:18,height:18,rx:2}]],
    upload: [['path',{d:'M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4'}],['polyline',{points:'17 8 12 3 7 8'}],['line',{x1:12,y1:3,x2:12,y2:15}]]
  };
  document.querySelectorAll('[data-icon]').forEach(element => {
    const svg = document.createElementNS('http://www.w3.org/2000/svg','svg');
    Object.entries({viewBox:'0 0 24 24',fill:'none',stroke:'currentColor','stroke-width':2,'stroke-linecap':'round','stroke-linejoin':'round','aria-hidden':'true'}).forEach(([key,value])=>svg.setAttribute(key,value));
    (icons[element.dataset.icon] || []).forEach(([tag,attributes])=>{
      const child=document.createElementNS(svg.namespaceURI,tag);
      Object.entries(attributes).forEach(([key,value])=>child.setAttribute(key,value));
      svg.append(child);
    });
    element.classList.add('icon');
    element.append(svg);
  });
})();
