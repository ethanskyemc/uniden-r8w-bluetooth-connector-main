#pragma once

// The configuration page, served verbatim from flash. Self-contained on
// purpose: the AP has no internet, so no fonts, CDNs, or frameworks — one
// document, inline CSS and JS. Every screen-art tile comes from
// monitor_panel_state_json(): screen ids, preview colors, and the 6x10
// character grids the firmware compiled from screen_art.h, so an edited
// drawing previews true without touching this file. The one exception is
// the two new-signal blip tiles, whose geometry is code, not art: they
// mirror render()'s constants (top half red / top row amber {255,144,0},
// 80 ms) and must be kept in step with r8w_monitor.cpp by hand. The
// preview render code (boost/grid/tile, the preview lists, and those blip
// tiles) is duplicated in the desktop USB page, web/serial-panel.html —
// keep the two pages in step when changing either. LED colors are boosted
// client-side for screen visibility (a 12/255 face level is nearly black
// on an LCD); the note under the previews says so.

// No PROGMEM: on ESP32 const data already lives in memory-mapped flash, and
// the attribute does not parse alongside constexpr.
inline constexpr const char kWebPanelPage[] = R"R8WPAGE(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>R8W panel</title>
<style>
:root{color-scheme:dark}
*{box-sizing:border-box;margin:0}
body{background:#0b0e13;color:#dce3ee;font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif;padding:20px 16px 40px;max-width:780px;margin:0 auto}
h1{font-size:24px;display:flex;align-items:baseline;gap:12px}
#link{font-size:12px;font-weight:600;text-transform:uppercase;letter-spacing:.07em;padding:3px 10px;border-radius:999px;background:#1a2130;color:#8fa3c0}
h2{font-size:12px;text-transform:uppercase;letter-spacing:.09em;color:#8fa3c0;margin:28px 0 10px}
.note{color:#7d8ca3;font-size:12px;margin:-4px 0 12px}
.modes{display:grid;grid-template-columns:1fr 1fr;gap:12px}
@media(max-width:480px){.modes{grid-template-columns:1fr}}
.mode{background:#131824;border:2px solid #232b3d;border-radius:12px;padding:14px 16px;cursor:pointer;text-align:left;color:inherit;font:inherit}
.mode strong{display:block;font-size:19px;margin-bottom:4px}
.mode span{color:#93a4bd;font-size:12px}
.mode.sel{border-color:#4f8cff;background:#141d33}
.mode.sel strong::after{content:" \2713";color:#4f8cff}
.tiles{display:grid;grid-template-columns:repeat(auto-fill,minmax(150px,1fr));gap:12px}
.tile{background:#131824;border:1px solid #1f2637;border-radius:10px;padding:10px}
.grid{display:grid;grid-template-columns:repeat(10,11px);gap:2px;justify-content:center;padding:7px;background:#04060a;border-radius:6px}
.px{width:11px;height:11px;border-radius:3px;background:#141926}
.cap{margin-top:8px;font-size:15px}
.sub{color:#7d8ca3;font-size:12px;margin-top:2px}
#toast{position:fixed;left:50%;bottom:22px;transform:translateX(-50%);background:#182338;border:1px solid #2c3a57;border-radius:8px;padding:8px 16px;font-size:15px;opacity:0;pointer-events:none;transition:opacity .25s}
#toast.show{opacity:1}
#toast.bad{border-color:#8a3040;background:#2c1620}
#err{display:none;background:#2c1620;border:1px solid #8a3040;border-radius:10px;padding:14px 16px;margin-top:20px}
#err button{margin-top:8px;background:#432;border:1px solid #8a3040;border-radius:6px;color:inherit;font:inherit;padding:6px 14px;cursor:pointer}
footer{margin-top:34px;color:#63718a;font-size:12px;line-height:1.5}
</style>
</head>
<body>
<h1>R8W panel <span id="link">&hellip;</span></h1>
<div id="err"><strong>Can&rsquo;t reach the unit.</strong><br>It may be busy connecting to the detector; that can block for ~10&nbsp;s.<br><button onclick="load()">Retry</button></div>
<div id="main" style="display:none">
  <h2>Display mode</h2>
  <div class="modes">
    <button id="mNormal" class="mode" onclick="setMode('normal')"><strong>Normal</strong><span>A face for every link state while idle; full alert screens.</span></button>
    <button id="mSilent" class="mode" onclick="setMode('silent')"><strong>Silent</strong><span>Minimal light. Connected with nothing detected: every pixel off. Alerts still display in full.</span></button>
  </div>
  <h2>Idle &amp; link state</h2>
  <div class="note" id="idleNote"></div>
  <div class="tiles" id="idleTiles"></div>
  <h2>Alerts (identical in both modes)</h2>
  <div class="note">A detection always owns the whole panel. Strength cells shown at an example level.</div>
  <div class="tiles" id="alertTiles"></div>
  <h2>New-signal blips (identical in both modes)</h2>
  <div class="note">One 80&nbsp;ms flash per new signal, full brightness, never repeated.</div>
  <div class="tiles" id="blipTiles"></div>
  <footer>Previews are drawn from this build&rsquo;s compiled screen art, brightened for screen visibility; the real panel is much dimmer.<br>Changes apply instantly and persist across reboots. The access point powers off after a few idle minutes; press the BOOT button on the XIAO to bring it back.</footer>
</div>
<div id="toast"></div>
<script>
"use strict";
let data=null,sel=null,toastTimer=null,inflight=0;
const $=id=>document.getElementById(id);
function toast(msg,bad){const t=$('toast');t.textContent=msg;t.className=bad?'show bad':'show';clearTimeout(toastTimer);toastTimer=setTimeout(()=>{t.className='';},2400);}
function boost(c){const m=Math.max(c[0],c[1],c[2]);if(!m)return null;const f=Math.min(210/m,18);return 'rgb('+c.map(v=>Math.min(255,Math.round(v*f))).join(',')+')';}
function screen(id){return data.screens.find(s=>s.id===id)||null;}
function darkRows(){return Array(6).fill('..........');}
function cornerRows(){const r=darkRows();const p=data.silent_pixel||[0,9];r[p[0]]=r[p[0]].substring(0,p[1])+'#'+r[p[0]].substring(p[1]+1);return r;}
function grid(rows,color,strength){
  const g=document.createElement('div');g.className='grid';
  const lit=boost(color);
  for(let y=0;y<6;y++)for(let x=0;x<10;x++){
    const d=document.createElement('div');d.className='px';
    const ch=rows[y][x];
    let on=ch==='#';
    if(ch>='1'&&ch<='8')on=strength!=null&&strength>=+ch;
    if(on&&lit){d.style.background=lit;d.style.boxShadow='0 0 6px '+lit;}
    g.appendChild(d);
  }
  return g;
}
function tile(title,sub,rows,color,strength){
  const t=document.createElement('div');t.className='tile';
  t.appendChild(grid(rows,color,strength));
  const c=document.createElement('div');c.className='cap';c.textContent=title;t.appendChild(c);
  const s=document.createElement('div');s.className='sub';s.textContent=sub||' ';t.appendChild(s);
  return t;
}
function renderModes(){
  $('mNormal').className='mode'+(sel==='normal'?' sel':'');
  $('mSilent').className='mode'+(sel==='silent'?' sel':'');
}
function renderPreviews(){
  const silent=sel==='silent';
  $('idleNote').textContent=silent
    ?'Silent: one dim corner pixel while not connected; once connected with nothing detected, the panel is completely dark. Boot greeting and selftest sweep are skipped.'
    :'Normal: a face in the state hue; the connected face greets in green for 5 s, then idles white with a gentle bob.';
  const idle=$('idleTiles');idle.textContent='';
  const IDLE=[
    ['greeting','Boot greeting',silent?'skipped':'warm amber, fades in and out'],
    ['face_scanning','Scanning',silent?'corner pixel, blue':'wide-eyed, blue'],
    ['face_connecting','Connecting',silent?'corner pixel, amber':'>< effort, amber'],
    ['face_connected','Connected, no alerts',silent?'every pixel off':'green 5 s, then white, bobs'],
    ['face_backoff','Backoff / fault',silent?'corner pixel, red':'sad, red']
  ];
  for(const [id,title,sub] of IDLE){
    const s=screen(id);if(!s)continue;
    let rows=s.rows;
    if(silent)rows=(id==='greeting'||id==='face_connected')?darkRows():cornerRows();
    idle.appendChild(tile(title,sub,rows,s.color,null));
  }
  const al=$('alertTiles');al.textContent='';
  const ALERTS=[
    ['alert_ka','Ka band','strength 7 of 8',7],
    ['alert_k','K band','strength 5 of 8',5],
    ['alert_x','X band','strength 4 of 8',4],
    ['alert_other','Other (MRCD…)','strength 3 of 8',3],
    ['alert_laser','Laser','full brightness, ignores mute',8],
    ['direction_front','Direction: front','R8 only, one alert, Ka shown',5],
    ['direction_rear','Direction: rear','R8 only, one alert, Ka shown',5],
    ['direction_side','Direction: side','R8 only, one alert, Ka shown',5]
  ];
  for(const [id,title,sub,st] of ALERTS){
    const s=screen(id);if(!s)continue;
    al.appendChild(tile(title,sub,s.rows,s.color,st));
  }
  const bl=$('blipTiles');bl.textContent='';
  const half=['##########','##########','##########','..........','..........','..........'];
  const row1=['##########','..........','..........','..........','..........','..........'];
  bl.appendChild(tile('New Ka signal','top half, red, 80 ms',half,[255,0,0],null));
  bl.appendChild(tile('New K signal','top row, amber, 80 ms',row1,[255,144,0],null));
}
function setLink(s){$('link').textContent=s;}
async function setMode(m){
  if(!data||sel===m)return;
  const prev=data.mode;
  sel=m;renderModes();renderPreviews();
  inflight++;
  try{
    const r=await fetch('/api/mode',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'mode='+m});
    const j=await r.json();
    if(!r.ok||!j.ok)throw new Error('rejected');
    data.mode=m;
    toast(j.persisted?'Saved to the unit':'Applied, but could not persist to flash',!j.persisted);
  }catch(e){
    sel=prev;renderModes();renderPreviews();
    toast('Could not reach the unit; reverted',true);
  }finally{
    inflight--;
  }
}
async function load(){
  try{
    const r=await fetch('/api/panel');
    if(!r.ok)throw new Error('http '+r.status);
    data=await r.json();
    sel=data.mode;
    $('err').style.display='none';
    $('main').style.display='';
    renderModes();renderPreviews();setLink(data.link);
  }catch(e){
    $('err').style.display='block';
  }
}
setInterval(async()=>{
  if(!data){return;}
  try{
    const r=await fetch('/api/panel?link=1');
    const j=await r.json();
    setLink(j.link);
    // Adopt the unit's reported mode when no save is in flight, so a change
    // made from another phone (or a save that landed after its response was
    // lost) cannot leave this page showing a mode the unit is not running.
    if(!inflight&&(j.mode==='normal'||j.mode==='silent')&&j.mode!==sel){
      sel=data.mode=j.mode;renderModes();renderPreviews();
    }
  }catch(e){}
},4000);
load();
</script>
</body>
</html>
)R8WPAGE";
