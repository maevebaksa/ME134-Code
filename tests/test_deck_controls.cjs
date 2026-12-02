// Exercise the actual page controller with a simulated DOM, gamepad and UDP bridge.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const html = fs.readFileSync('tools/deck.html', 'utf8');
const calls = [], events = {}, elements = {};
function element() {
  return {value:'', checked:false, textContent:'', dataset:{}, disabled:false,
    addEventListener(name,fn){this[name]=fn}, setAttribute(){}, append(){},
    replaceChildren(){}, add(){}, setPointerCapture(){},
    getContext(){return new Proxy({}, {get:()=>()=>{}})}};
}
for (const match of html.matchAll(/id="([^"]+)"/g)) elements[match[1]]=element();
Object.assign(elements.map,{width:1000,height:360});
for(const [id,value] of Object.entries({strength:'45',freq:'2.5',bias:'0',arrival:'-45',poll:'10'}))elements[id].value=value;
const buttons = [...html.matchAll(/data-cmd="([^"]+)"/g)].map(m=>Object.assign(element(),{dataset:{cmd:m[1]}}));
let gamepad=null, frame;
const context = vm.createContext({
  console, Date, Math, Number, String, Array, Promise, Error, setTimeout,
  document:{getElementById:id=>elements[id],querySelectorAll:()=>buttons,createElement:element,
    addEventListener:(name,fn)=>events[name]=fn,hasFocus:()=>true,hidden:false},
  window:{addEventListener:(name,fn)=>events[name]=fn,open(){}},
  navigator:{getGamepads:()=>[gamepad]},performance:{now:()=>1000},
  localStorage:{getItem:()=>null,setItem(){}},Option:function(){},
  requestAnimationFrame:fn=>frame=fn,setInterval(){},
  fetch:async(path,options)=>{
    if(!options)return {json:async()=>({width:2,height:1,beacons:[{id:1,x:0,y:0,rssi1m:-59,exponent:2}]})};
    const body=JSON.parse(options.body);calls.push(body.command);
    return {ok:true,json:async()=>({reply:body.command==='status'?'state=standby control=manual beacons=':'ok '+body.command})};
  }
});
const settle=()=>new Promise(resolve=>setImmediate(resolve));
(async()=>{
  vm.runInContext(html.split('<script>')[1].split('</script>')[0],context);
  await settle();elements.ip.value='127.0.0.1';await elements.connect.onclick();await settle();
  gamepad={mapping:'standard',axes:[.5],buttons:[{pressed:true},{pressed:false}]};
  frame(2000);await settle();assert(calls.includes('drive 45 2.5 50'));
  gamepad.buttons[0].pressed=false;frame(2200);await settle();assert.equal(calls.at(-1),'standby');
  const tag=buttons.find(b=>b.dataset.cmd==='tag');await tag.onclick();await settle();
  const count=calls.length;events.blur();await settle();assert.equal(calls.length,count,'Opening video must not cancel camera mode');
  gamepad.buttons[0].pressed=true;frame(2500);await settle();
  // Mode selection inhibits a held button until it is released.
  await buttons.find(b=>b.dataset.cmd==='ble').onclick();frame(2700);await settle();assert.equal(calls.at(-1),'ble');
  gamepad.buttons[0].pressed=false;frame(2800);gamepad.buttons[0].pressed=true;frame(3000);await settle();
  gamepad=null;frame(3200);await settle();assert.equal(calls.at(-1),'standby','Unplugging gamepad stops manual drive');
  await buttons.find(b=>b.dataset.cmd==='sleep').onclick();await settle();
  const asleepCalls=calls.length;await vm.runInContext('poll()',context);await settle();
  assert.equal(calls.length,asleepCalls,'Telemetry must not keep waking a sleeping fish');
  await buttons.find(b=>b.dataset.cmd==='wake').onclick();await vm.runInContext('poll()',context);await settle();
  assert.equal(calls.at(-1),'status');
  console.log('Gamepad drive/release, mode transition, camera focus, disconnect and sleep/wake checks passed');
})().catch(error=>{console.error(error);process.exitCode=1});
