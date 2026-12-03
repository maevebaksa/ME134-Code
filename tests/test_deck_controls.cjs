// Exercise the actual page controller with a simulated DOM, gamepad and UDP bridge.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const html = fs.readFileSync('tools/deck.html', 'utf8');
const calls = [], requests = [], events = {}, elements = {};
let identifyFailure=false, wrongBeacon=false, beaconTimeouts=0;
const stored={};
function element() {
  return {value:'', checked:false, textContent:'', dataset:{}, disabled:false,
    children:[],attributes:{},focus(){},addEventListener(name,fn){this[name]=fn}, setAttribute(name,value){this.attributes[name]=value}, append(...items){this.children.push(...items)},
    replaceChildren(...items){this.children=items}, add(option){if(!this.value)this.value=option.value}, setPointerCapture(){},
    getContext(){return new Proxy({}, {get:()=>()=>{}})}};
}
for (const match of html.matchAll(/id="([^"]+)"/g)) elements[match[1]]=element();
Object.assign(elements.map,{width:1000,height:360});
for(const [id,value] of Object.entries({strength:'45',freq:'2.5',bias:'0',arrival:'-45',poll:'10'}))elements[id].value=value;
const buttons = [...html.matchAll(/data-cmd="([^"]+)"/g)].map(m=>Object.assign(element(),{dataset:{cmd:m[1]}}));
let gamepad=null, frame, captureResolve;
const context = vm.createContext({
  console, Date, Math, Number, String, Array, Promise, Error, setTimeout,
  document:{getElementById:id=>elements[id],querySelectorAll:()=>buttons,createElement:element,
    addEventListener:(name,fn)=>events[name]=fn,hasFocus:()=>true,hidden:false},
  window:{addEventListener:(name,fn)=>events[name]=fn,open(){}},
  navigator:{getGamepads:()=>[gamepad]},performance:{now:()=>1000},
  localStorage:{getItem:key=>stored[key]??null,setItem(key,value){stored[key]=value}},Option:function(label,value){this.value=String(value)},
  requestAnimationFrame:fn=>frame=fn,setInterval(){},
  fetch:async(path,options)=>{
    if(!options)return {json:async()=>({width:2,height:1,beacons:[{id:1,x:0,y:0,rssi1m:-59,exponent:2}]})};
    const body=JSON.parse(options.body);
    requests.push({path,...body});
    if(path==='/api/update')return {ok:true,json:async()=>({updated:false,revision:'12345678'})};
    if(body.ip==='192.0.2.20'&&body.command==='status'){
      if(beaconTimeouts>0){--beaconTimeouts;return {ok:false,json:async()=>({error:'No reply'})}}
      return {ok:true,json:async()=>({reply:'device=beacon id='+(wrongBeacon?'9':'3')+' mode=awake poll=10'})};
    }
    if(body.ip==='192.0.2.20'&&['sleep','wake'].includes(body.command))return {ok:true,json:async()=>({reply:body.command==='sleep'?'ok beacon sleeping poll=10 id=3':'ok beacon awake id=3'})};
    if(path==='/api/discover')return {ok:true,json:async()=>[{ip:'192.0.2.20',status:'device=beacon id=3 tx=-12'}]};
    if(body.command==='identify')return {ok:true,json:async()=>({reply:identifyFailure?'err no identification LED configured':'ok identifying id=3 seconds=8'})};
    if(path==='/api/calibration/capture')return new Promise(resolve=>{captureResolve=()=>resolve({ok:true,json:async()=>({rssi:-50,spread:1,count:20})})});
    if(path==='/api/calibration/fit')return {ok:true,json:async()=>({rssi1m:-61,exponent:2.4,residual:.5})};
    if(path==='/api/layout')return {ok:true,json:async()=>body};
    calls.push(body.command);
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
  elements.calDistance.value='.3';
  const capture=elements.calCapture.onclick();await settle();await settle();
  assert.equal(calls.at(-1),'ble');
  gamepad={mapping:'standard',axes:[.5],buttons:[{pressed:true},{pressed:false}]};
  const during=calls.length;frame(5000);await settle();assert.equal(calls.length,during,'Calibration inhibits gamepad swimming');
  await buttons.find(b=>b.dataset.cmd==='tag').onclick();assert.equal(calls.length,during,'Calibration inhibits mode changes');
  await elements.stop.onclick();captureResolve();await capture;
  assert.match(elements.calStatus.textContent,/cancelled/);
  assert.equal(vm.runInContext('Object.keys(calibrationPoints).length',context),0);
  const completed=elements.calCapture.onclick();await settle();await settle();captureResolve();await completed;
  assert.equal(vm.runInContext('calibrationPoints[1].length',context),1);
  await elements.calApply.onclick();
  assert.equal(vm.runInContext('layout.beacons[0].rssi1m',context),-61);
  assert.match(elements.calStatus.textContent,/Saved beacon 1/);
  vm.runInContext("readSteering('state=standby trim=7 reverse=1')",context);
  assert.equal(elements.trim.value,'7');assert.equal(elements.flip.checked,true);
  elements.trim.value='12';elements.trim.oninput();
  vm.runInContext("readSteering('state=standby trim=0 reverse=0')",context);
  assert.equal(elements.trim.value,'12','Polling must not overwrite unsaved trim');
  const startSave=calls.length;await elements.saveSteering.onclick();
  assert.deepEqual(calls.slice(startSave),['standby','steering 12 1','center','save']);
  gamepad.buttons[0].pressed=false;frame(6000);gamepad.buttons[0].pressed=true;frame(6200);await settle();
  assert.equal(calls.at(-1),'drive 45 2.5 50','Do not double-invert steering in the client');
  gamepad.buttons[0].pressed=false;frame(6400);await settle();
  gamepad.buttons[0].pressed=true;frame(6600);await settle();
  await elements.navPool.onclick();await settle();
  assert.equal(calls.at(-1),'standby','Leaving Drive must stop manual swimming');
  assert.equal(elements.panelDrive.hidden,true);assert.equal(elements.panelPool.hidden,false);
  assert.equal(elements.navPool.attributes['aria-selected'],'true');
  assert.equal(elements.navDrive.tabIndex,-1);
  gamepad.buttons[0].pressed=false;frame(6800);gamepad.buttons[0].pressed=true;frame(7000);await settle();
  assert.equal(calls.at(-1),'standby','No hidden gamepad drive on Pool tab');
  elements.navDrive.onclick();frame(7200);await settle();
  assert.equal(calls.at(-1),'standby','Returning with held A must not restart swimming');
  gamepad.buttons[0].pressed=false;frame(7400);gamepad.buttons[0].pressed=true;frame(7600);await settle();
  assert.equal(calls.at(-1),'drive 45 2.5 50');
  elements.navDrive.onkeydown({key:'End',preventDefault(){}});await settle();
  assert.equal(elements.panelSystem.hidden,false);assert.equal(calls.at(-1),'standby');
  elements.navSystem.onkeydown({key:'Home',preventDefault(){}});
  assert.equal(elements.panelDrive.hidden,false);
  await elements.findBeacons.onclick();
  assert.equal(JSON.parse(stored['flapper.beacons'])[0].ip,'192.0.2.20');
  const beaconRow=elements.beaconLinks.children[0];
  assert.match(beaconRow.children[0].textContent,/Beacon 3/);
  await beaconRow.children[1].onclick();
  assert.deepEqual(requests.at(-1),{path:'/api/command',ip:'192.0.2.20',port:4211,command:'identify'});
  assert.match(beaconRow.children[3].textContent,/8 seconds/);
  identifyFailure=true;await beaconRow.children[1].onclick();
  assert.match(beaconRow.children[3].textContent,/no identification LED/);
  assert.equal(beaconRow.children[1].disabled,false);
  await beaconRow.children[4].onclick();assert.equal(requests.at(-1).command,'sleep');assert.match(beaconRow.children[6].textContent,/sleeping/);
  beaconTimeouts=2;await beaconRow.children[5].onclick();assert.equal(beaconTimeouts,0);assert.equal(requests.at(-1).command,'wake');assert.match(beaconRow.children[6].textContent,/awake/);
  wrongBeacon=true;await beaconRow.children[5].onclick();assert.equal(requests.at(-1).command,'status');
  assert.match(beaconRow.children[3].textContent,/identity changed/);
  console.log('Gamepad drive/release, mode transition, camera focus, disconnect and sleep/wake checks passed');
  await elements.updateController.onclick();
  assert.equal(requests.at(-1).path,'/api/update');
  assert.equal(requests.at(-2).command,'standby');
  assert.match(elements.updateStatus.textContent,/Already up to date/);
  assert.equal(elements.updateController.disabled,false);
  console.log('Calibration capture, motion inhibition, cancellation and saved fit checks passed');
  console.log('Saved trim/reversal, status sync and no double inversion checks passed');
  console.log('Tab visibility, keyboard navigation and manual-drive stop/inhibition checks passed');
  console.log('Beacon identification targets selected beacon IP/port and reports errors');
  console.log('Beacon sleep/wake retries, remembered addresses and identity mismatch rejection passed');
})().catch(error=>{console.error(error);process.exitCode=1});
