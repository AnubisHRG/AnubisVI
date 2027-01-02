#pragma once

namespace ol::loader {

inline constexpr char browserUi[] = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="dark">
<title>AnubisVI remote</title>
<style>
:root{color-scheme:dark;font-family:system-ui,-apple-system,"Segoe UI",sans-serif;background:#080c19;color:#f7f0e2;font-synthesis:none;text-rendering:optimizeLegibility}
*{box-sizing:border-box}
body{margin:0;min-height:100vh;background:radial-gradient(ellipse at 50% -20%,#1b2a50 0,#0c1225 48%,#080c19 100%)}
header{padding:24px 18px 18px;text-align:center;border-bottom:1px solid #293451}
h1{margin:0;color:#ffe2a0;font-size:clamp(25px,6vw,38px);letter-spacing:.14em}
.subtitle{margin:5px 0 14px;color:#8fcaff;font-weight:700;letter-spacing:.13em}
.status{display:flex;justify-content:center;flex-wrap:wrap;gap:8px}
.badge{padding:5px 11px;border:1px solid #374768;border-radius:20px;color:#dce6fa;font-size:13px}
main{width:min(860px,100%);margin:0 auto;padding:16px}
.toolbar,.remote,.card{border:1px solid #293451;border-radius:12px;background:#10172a}
.toolbar{display:flex;align-items:center;gap:8px;flex-wrap:wrap;padding:10px;margin-bottom:12px}
button,select,input{font:inherit}
button{color:#f7f0e2;background:#19233b;border:1px solid #49618e;border-radius:8px;padding:9px 12px;cursor:pointer}
button:hover:not(:disabled){background:#243459;border-color:#82bfff}
button:focus-visible,select:focus-visible,input:focus-visible{outline:2px solid #86c9ff;outline-offset:2px}
button:disabled,select:disabled,input:disabled{opacity:.48;cursor:not-allowed}
.primary{background:#284477;border-color:#679fe5}
.spacer{flex:1}
.remote{display:flex;align-items:center;justify-content:center;gap:8px;padding:12px;margin-bottom:12px}
.remote .arrows{display:grid;grid-template-columns:repeat(3,48px);grid-template-rows:repeat(2,42px);gap:4px}
.remote .arrows button{padding:4px;font-size:20px}
.remote .up{grid-column:2}
.remote .left{grid-column:1;grid-row:2}
.remote .down{grid-column:2;grid-row:2}
.remote .right{grid-column:3;grid-row:2}
.remote .other{display:flex;gap:8px}
.card{overflow:hidden}
.page-head{padding:14px;border-bottom:1px solid #293451}
.crumb{display:flex;align-items:center;gap:8px;flex-wrap:wrap}
h2{margin:0;color:#ffe2a0;font-size:19px}
.rows{padding:8px}
.row{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:11px 9px;border-bottom:1px solid #202a40}
.row:last-child{border-bottom:0}
.row-label{min-width:0;font-weight:650;overflow-wrap:anywhere}
.row-about,.empty{color:#b9c5d8;font-size:13px}
.row-about{margin-top:3px}
.row-control{flex:0 0 auto;display:flex;align-items:center;gap:8px}
.row-control input[type=range]{width:min(38vw,190px);accent-color:#80bfff}
.row-control select{max-width:min(42vw,220px);padding:7px;color:#f7f0e2;background:#19233b;border:1px solid #49618e;border-radius:7px}
.value{min-width:38px;text-align:right;color:#ffe2a0;font-variant-numeric:tabular-nums}
.section{padding:12px 9px 5px;color:#86c9ff;font-weight:750;letter-spacing:.08em;text-transform:uppercase}
.empty{padding:16px 9px}
#notice{min-height:22px;margin:10px 2px;color:#ffe2a0;font-size:14px}
.footer{padding:14px 4px;text-align:center;color:#8795ad;font-size:12px}
@media(max-width:480px){main{padding:11px}.toolbar{gap:6px}.toolbar button{padding:8px 9px}.row{align-items:flex-start}.row-control{padding-top:2px}.remote{gap:14px}}
</style>
</head>
<body>
<header>
<h1>ANUBISVI</h1>
<div class="subtitle">PHARAOH EDITION · MENU REMOTE</div>
<div class="status"><span class="badge" id="connection">Connecting…</span><span class="badge" id="game">Checking game…</span><span class="badge" id="tv">TV menu: …</span></div>
</header>
<main>
<section class="toolbar" aria-label="Menu controls">
<button class="primary" id="open">Open menu</button><button id="close">Close menu</button><button id="show">Show this page on TV</button><span class="spacer"></span><button id="refresh">Refresh</button>
</section>
<section class="remote" aria-label="Controller buttons">
<div class="arrows">
<button class="up" data-button="up" aria-label="Up">↑</button>
<button class="left" data-button="left" aria-label="Left">←</button>
<button class="down" data-button="down" aria-label="Down">↓</button>
<button class="right" data-button="right" aria-label="Right">→</button>
</div>
<div class="other"><button data-button="circle">Back</button><button class="primary" data-button="cross">Select</button></div>
</section>
<section class="card">
<div class="page-head"><div class="crumb"><button id="back" aria-label="Parent page">← Back</button><h2 id="title">Menu</h2></div></div>
<div class="rows" id="rows" aria-live="polite"><div class="empty">Connecting to the menu…</div></div>
</section>
<div id="notice" role="status" aria-live="polite"></div>
<div class="footer">Local network remote · Keep “Allow external apps” off when you are done.</div>
</main>
<script>
"use strict";
const $=id=>document.getElementById(id);
const rows=$("rows");
let pagePath="";
let inGame=false;
let busy=false;
async function request(url,options){
 const response=await fetch(url,{cache:"no-store",...options});
 const text=await response.text();
 let data={};
 try{data=text?JSON.parse(text):{};}catch{throw new Error("The menu returned an unreadable response.");}
 if(!response.ok||data.ok===false)throw new Error(data.message||("HTTP "+response.status));
 return data;
}
function post(url,data){
 return request(url,{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(data||{})});
}
function notice(text,isError){
 $("notice").textContent=text||"";
 $("notice").style.color=isError?"#ff9b9b":"#ffe2a0";
}
function element(tag,className,text){
 const node=document.createElement(tag);
 if(className)node.className=className;
 if(text!==undefined)node.textContent=text;
 return node;
}
function makeButton(text,action,className){
 const button=element("button",className||"",text);
 button.disabled=busy||!inGame;
 button.addEventListener("click",()=>run(action));
 return button;
}
function run(action){
 if(busy)return;
 busy=true;
 updateDisabled();
 Promise.resolve().then(action).then(()=>notice("",false)).catch(error=>notice(error.message,true)).finally(()=>{
  busy=false;
  updateDisabled();
  refresh();
 });
}
function updateDisabled(){
 document.querySelectorAll("button[data-button]").forEach(button=>button.disabled=busy||!inGame);
 ["open","close","show","refresh","back"].forEach(id=>$(id).disabled=busy||!inGame||(id==="back"&&!pagePath));
}
async function loadPage(){
 const suffix=pagePath?"?path="+encodeURIComponent(pagePath):"";
 const page=await request("/v1/page"+suffix);
 $("title").textContent=page.title||"Menu";
 rows.replaceChildren();
 for(const row of page.rows||[]){
  if(row.kind==="section"){rows.append(element("div","section",row.label));continue;}
  const item=element("div","row");
  const description=element("div","");
  description.append(element("div","row-label",row.label||row.id||""));
  if(row.about)description.append(element("div","row-about",row.about));
  const control=element("div","row-control");
  const disabled=busy||!inGame||row.available===false;
  if(row.kind==="page"){
   const button=element("button","", "Open");
   button.disabled=disabled;
   button.setAttribute("aria-label","Open "+(row.label||"page"));
   button.addEventListener("click",()=>{pagePath=row.path||"";refresh();});
   control.append(button);
  }else if(row.kind==="toggle"){
   const button=element("button",row.value?"primary":"","");
   button.textContent=row.value?"On":"Off";
   button.setAttribute("aria-pressed",String(!!row.value));
   button.setAttribute("aria-label",(row.label||"Toggle")+" "+(row.value?"on":"off"));
   button.disabled=disabled;
   button.addEventListener("click",()=>run(()=>post("/v1/set",{path:pagePath,row:row.id,value:!row.value})));
   control.append(button);
  }else if(row.kind==="number"){
   const range=document.createElement("input");
   range.type="range";range.min=row.min;range.max=row.max;range.step=row.step||1;range.value=row.value;
   range.disabled=disabled;
   const value=element("span","value");
   const format=number=>Number(number).toFixed(row.decimals||0)+(row.unit||"");
   value.textContent=format(row.value);
   range.addEventListener("input",()=>value.textContent=format(range.value));
   range.addEventListener("change",()=>run(()=>post("/v1/set",{path:pagePath,row:row.id,value:Number(range.value)})));
   control.append(range,value);
   if(row.press){
    const press=makeButton("Press",()=>post("/v1/press",{path:pagePath,row:row.id}));
    press.disabled=disabled;control.append(press);
   }
  }else if(row.kind==="choice"){
   const select=document.createElement("select");
   select.disabled=disabled;
   (row.names||[]).forEach((name,index)=>{
    const option=document.createElement("option");option.value=String(index);option.textContent=name;
    option.selected=index===row.value;select.append(option);
   });
   select.setAttribute("aria-label",row.label||"Choice");
   select.addEventListener("change",()=>run(()=>post("/v1/set",{path:pagePath,row:row.id,value:Number(select.value)})));
   control.append(select);
   if(row.press){
    const press=makeButton("Press",()=>post("/v1/press",{path:pagePath,row:row.id}));
    press.disabled=disabled;control.append(press);
   }
  }else if(row.kind==="action"){
   const button=makeButton("Run",()=>post("/v1/press",{path:pagePath,row:row.id}));
   button.disabled=disabled;control.append(button);
  }else if(row.kind==="info"&&row.value!==undefined){
   control.append(element("span","value",String(row.value)));
  }
  item.append(description,control);
  rows.append(item);
 }
 if(!page.rows||page.rows.length===0)rows.append(element("div","empty","This page has no items."));
}
async function refresh(){
 if(busy)return;
 try{
  const [info,menu]=await Promise.all([request("/v1/info"),request("/v1/menu")]);
  inGame=!!info.inGame;
  $("connection").textContent=info.menu+" v"+info.version+" · API "+info.api;
  $("game").textContent=inGame?"Story mode ready":"Waiting for story mode";
  $("tv").textContent="TV menu: "+(menu.open?"Open":"Closed");
  updateDisabled();
  if(inGame)await loadPage();
  else{
   $("title").textContent="Menu";
   rows.replaceChildren(element("div","empty","Load a story save to browse and control the menu."));
  }
 }catch(error){
  inGame=false;
  $("connection").textContent="Not connected";
  $("game").textContent="Check the console address and Allow external apps";
  $("tv").textContent="TV menu: unavailable";
  updateDisabled();
  $("title").textContent="Connection error";
  rows.replaceChildren(element("div","empty",error.message));
 }
}
$("open").addEventListener("click",()=>run(()=>post("/v1/menu/open")));
$("close").addEventListener("click",()=>run(()=>post("/v1/menu/close")));
$("show").addEventListener("click",()=>run(()=>post("/v1/menu/open",pagePath?{path:pagePath}:{})));
$("refresh").addEventListener("click",refresh);
$("back").addEventListener("click",()=>{pagePath=pagePath.split("/").slice(0,-1).join("/");refresh();});
document.querySelectorAll("button[data-button]").forEach(button=>button.addEventListener("click",()=>run(()=>post("/v1/menu/button",{button:button.dataset.button}))));
refresh();
setInterval(refresh,3000);
</script>
</body>
</html>
)HTML";

} // namespace ol::loader
