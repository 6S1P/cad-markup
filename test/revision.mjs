// Local integration test. Only the throwaway process with the matching PID is used.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {setTimeout as pause} from 'node:timers/promises';
const temp=fs.mkdtempSync(path.join(os.tmpdir(),'markup-stage-'));
const file=n=>path.join(temp,n+'.cad.json');
const write=(n,d)=>fs.writeFileSync(file(n),JSON.stringify(d));
const read=p=>JSON.parse(fs.readFileSync(p,'utf8'));
const d=read('app/tests/plate.cad.json');
write('Review R22',d);
d.parameters={gap:12};
d.parts[1].at=[43,'gap',0];
d.design={validation:{clearances:[{a:'strip',b:'stop',min:1}],sweep:{parameter:'gap',from:12,to:14,samples:4}}};
write('Review R23',d);
const threadId='01999999-1111-7000-8000-222222222222';
const app=spawn('app/build/cadmarkup.exe',[file('Review R22'),'--shot',path.join(temp,'stage.png'),'--light'],{
  windowsHide:true,env:{...process.env,CAD_MARKUP_PROFILE:temp,CAD_MARKUP_LIBRARY:temp,
    CAD_MARKUP_CODEX:path.resolve('test/fake-codex.mjs'),FAKE_CODEX_LOG:path.join(temp,'provider.log'),
    CAD_MARKUP_CLAUDE:path.resolve('test/fake-claude.mjs'),CAD_MARKUP_DEMO_COMMANDS:'wait=18000'}});
app.stdout.resume();
app.stderr.resume();
try {
  const desktop=path.join(temp,'desktop.json');
  for(let i=0;i<150 && !fs.existsSync(desktop);i++) await pause(100);
  const {port,token,pid}=read(desktop);
  assert.equal(pid,app.pid);
  const call=async(tool,args={},fail=false)=>{
    const response=await fetch('http://127.0.0.1:'+port+'/api/tool',{method:'POST',
      headers:{authorization:'Bearer '+token,'content-type':'application/json'},
      body:JSON.stringify({tool,session:'test-stage',args})});
    const result=await response.json();
    assert.equal(!!result.isError,fail,result.text);
    return result.text;
  };
  const status=async()=>JSON.parse(await call('cad_status'));
  let current=await status();
  for(let i=0;i<100 && !current.ready;i++) {await pause(100);current=await status();}
  assert.ok(current.ready);
  const stage=async(publish=true)=>JSON.parse(await call('cad_stage',{base:current.file,version:current.version,path:file('Review R23'),publish,threadId})).job;
  const wait=async(job,fail=false)=>JSON.parse(await call('cad_validate',{job},fail));
  const first=await stage(false);
  const result=await wait(first);
  assert.equal(result.poses,4);
  assert.equal(result.state,'ready');
  assert.equal((await status()).file,current.file);
  fs.appendFileSync(file('Review R23'),'\n');
  assert.equal(JSON.parse(await call('cad_publish',{job:first},true)).state,'held');
  const next=await wait(await stage());
  assert.equal(next.state,'published');
  const active=await status();
  assert.match(active.file,/Review R23/);
  assert.equal(active.version,current.version+1);
  await call('cad_stage',{base:current.file,version:current.version,path:file('Review R23')},true);
  current=active;
  const safe=await stage(false);
  await wait(safe);
  await call('cad_edit',{threadId,ops:[{op:'param',name:'gap',value:15}]});
  assert.equal(JSON.parse(await call('cad_publish',{job:safe},true)).state,'held');
  assert.equal((await status()).dirty,true);
  d.design.validation.clearances[0].min=30;
  write('Invalid R23',d);
  current=await status();
  const failed=JSON.parse(await call('cad_stage',{base:current.file,version:current.version,path:file('Invalid R23')})).job;
  assert.equal((await wait(failed,true)).state,'failed');
  assert.equal((await status()).file,current.file);
  console.log('Passed deferred switch, stale file, automatic switch, pose checks, edit conflict and clearance failure.');
} finally {
  if(app.exitCode===null) await Promise.race([new Promise(resolve=>app.once('exit',resolve)),pause(23000,undefined,{ref:false})]);
  if(app.exitCode===null) app.kill();
  console.log('Isolated test folder:',temp);
}
const report=read(path.join(temp,'stage-report.json'));
assert.equal(report.chatOptions.Provider,'Codex');
assert.ok(report.chatReplies>=1);
const log=fs.readFileSync(path.join(temp,'provider.log'),'utf8');
assert.ok(log.includes('thread/read') && !log.includes('turn/start'));
console.log('Selected the editing Codex history without sending a turn.');
