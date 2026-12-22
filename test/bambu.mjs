// Run from the repo root after building the app with tests enabled.
// The executable standing in for Studio records argv and never opens a slicer.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {setTimeout as delay} from 'node:timers/promises';

const dir=fs.mkdtempSync(path.join(os.tmpdir(),'markup-bambu-'));
const log=path.join(dir,'launches.jsonl');
const exe=path.resolve('app/build/fake_bambu.exe');
assert.ok(fs.existsSync(exe));
const model=path.join(dir,'Test assembly R23.cad.json');
const fixture=JSON.parse(fs.readFileSync('app/tests/plate.cad.json','utf8'));
fixture.parts[1].name='Stop / sample';
fs.writeFileSync(model,JSON.stringify(fixture));
const launches=()=>fs.existsSync(log)?fs.readFileSync(log,'utf8').trim().split('\n').filter(Boolean).map(s=>JSON.parse(s)):[];
const app=spawn('app/build/cadmarkup.exe',[model,'--shot',path.join(dir,'window.png'),'--light'],{
  windowsHide:true,stdio:'ignore',env:{...process.env,CAD_MARKUP_PROFILE:dir,CAD_MARKUP_LIBRARY:dir,
  CAD_MARKUP_CLAUDE:path.resolve('test/fake-claude.mjs'),CAD_MARKUP_CODEX:path.resolve('test/fake-codex.mjs'),
  CAD_MARKUP_BAMBU_STUDIO:exe,FAKE_BAMBU_LOG:log,
  CAD_MARKUP_DEMO_COMMANDS:'partaction=bambu:;partclick=strip;partclick=stop:ctrl;partaction=bambu:;key=Escape;partaction=bambu:strip;wait=1000;partclick=stop;checkpoint=selected;wait=12500'}});
async function until(test) {
  for(let i=0;i<160;i++) {
    if (test()) return;
    assert.equal(app.exitCode,null);
    await delay(100);
  }
  assert.fail('Timed out waiting for '+test);
}
function bounds(index) {
  const args=launches()[index];
  assert.equal(args.length,1);
  assert.equal(path.extname(args[0]),'.stl');
  const data=fs.readFileSync(args[0]);
  const n=data.readUInt32LE(80);
  assert.ok(n>0);
  assert.equal(data.length,84+50*n);
  return [0,1,2].map(axis=>{
    let min=Infinity,max=-Infinity;
    for(let j=0;j<n;j++) for(let k=0;k<3;k++) {
      const x=data.readFloatLE(96+j*50+k*12+axis*4);
      min=Math.min(min,x);max=Math.max(max,x);
    }
    return [Math.round(min),Math.round(max)];
  });
}
try {
  const checkpoint=path.join(dir,'window-selected.json');
  await until(()=>fs.existsSync(checkpoint) && launches().length===1);
  const selection=JSON.parse(fs.readFileSync(checkpoint,'utf8'));
  assert.ok(!selection.demoProblems?.length);
  assert.deepEqual(bounds(0),[[-50,50],[-5,5],[0,2]]);
  const {pid,token,port}=JSON.parse(fs.readFileSync(path.join(dir,'desktop.json'),'utf8'));
  assert.equal(pid,app.pid);
  async function tool(args,fail=false,name='cad_open_bambu'){
    const req=await fetch('http://127.0.0.1:'+port+'/api/tool',{method:'POST',
      headers:{authorization:'Bearer '+token,'content-type':'application/json'},
      body:JSON.stringify({tool:name,session:'handoff-test',args})});
    const result=await req.json();
    assert.equal(!!result.isError,fail,result.text);
    return result.text;
  }
  await tool({part:'missing'},true);
  await tool({part:''},true);
  await tool({part:'strip',path:'ignored'},true);
  await tool({});
  await until(()=>launches().length===2);
  assert.deepEqual(bounds(1),[[-5,5],[-5,5],[0,3]]);
  await tool({part:'strip'});
  await until(()=>launches().length===3);
  assert.deepEqual(bounds(2),bounds(0));
  assert.notEqual(launches()[0][0],launches()[2][0]);
  await tool({path:path.resolve('engine/examples/bracket.cad.json')},false,'cad_open');
  await tool({part:'strip'},true);
  await tool({});
  await until(()=>launches().length===4);
  assert.deepEqual(bounds(3).map(([a,b])=>b-a),[60,40,40]);
  console.log('Passed UI part, selected part, explicit ID, invalid requests, local geometry and standalone handoff.');
} finally {
  if(app.exitCode===null) await Promise.race([new Promise(resolve=>app.once('exit',resolve)),delay(20000,undefined,{ref:false})]);
  if(app.exitCode===null) app.kill();
  console.log('Test folder:',dir);
}
assert.equal(launches().length,4);
