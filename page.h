#pragma once
#include <Arduino.h>

const char PAGE[] PROGMEM = R"HTML(
<!doctype html><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>
body{font-family:sans-serif;background:#111;color:#eee;margin:12px;text-align:center}
button,input{font-size:16px;padding:10px;margin:3px;border:0;border-radius:8px}
button{background:#333;color:#fff}.used{background:#275}.cur{background:#c60}
.d{display:inline-grid;grid-template-columns:24px 36px 24px;gap:2px;margin:6px}
.d button{padding:8px 0;margin:0}
</style>
<h3>LED7 Setup</h3>
<h4>1. Teach the display</h4>
<p id="step">Press Start</p>
<button onclick="go(0)">Start</button><button onclick="go(i-1)">Back</button>
<button onclick="pick(0)">Nothing lit / Skip</button>
<p>Tap what is glowing:</p>
<div id="digits"></div><div id="extra"></div>
<h4>2. Use it</h4>
<button onclick="show(0)">Clock</button><button onclick="show(2)">All ON</button><br>
<input id="n" type="number" min="0" max="9999" placeholder="0-9999" style="width:110px">
<button onclick="show(1,n.value)">Show number</button><div id="ic"></div>
<script>
let i=0,codes=Array(42).fill(0),icons=0;
const $=id=>document.getElementById(id);
const names=['Colon','Dot','TF','USB','FM','AUX','Batt top','Batt bottom'];
// position of segments A..G in a 3x5 grid
const pos=[[1,2],[2,3],[4,3],[5,2],[4,1],[2,1],[3,2]];
function btn(parent,text,code){
  const b=document.createElement('button');
  b.textContent=text;b.dataset.c=code;b.onclick=()=>pick(code);
  parent.appendChild(b);return b;
}
for(let d=0;d<4;d++){
  const box=document.createElement('div');box.className='d';
  'ABCDEFG'.split('').forEach((s,k)=>{
    const b=btn(box,s,1+d*7+k);
    b.style.gridRow=pos[k][0];b.style.gridColumn=pos[k][1];
  });
  $('digits').appendChild(box);
}
names.forEach((t,k)=>btn($('extra'),t,29+k));
names.slice(2).forEach((t,k)=>{
  const b=document.createElement('button');b.textContent=t+' on/off';
  b.onclick=()=>{icons^=1<<k;b.classList.toggle('cur');fetch('/icons?v='+icons)};
  $('ic').appendChild(b);
});
function paint(){
  document.querySelectorAll('[data-c]').forEach(b=>{
    const c=+b.dataset.c;
    b.className=codes[i]==c?'cur':codes.includes(c)?'used':'';
  });
}
function go(k){
  if(k>41){$('step').textContent='Done! Saved. Press Clock.';show(0);return}
  i=Math.max(0,k);$('step').textContent='LED '+(i+1)+' of 42';
  fetch('/scan?i='+i);paint();
}
async function pick(c){
  codes[i]=c;await fetch('/set?i='+i+'&e='+c);go(i+1);
}
function show(m,v){fetch('/show?m='+m+(v!==undefined?'&n='+v:''))}
const t=new Date();
fetch('/time?t='+(t.getHours()*3600+t.getMinutes()*60+t.getSeconds()));
fetch('/codes').then(r=>r.json()).then(c=>{codes=c;paint()});
</script>
)HTML";
