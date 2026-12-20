// Local fixture for the saved-thread protocol. Never reads user sessions or logs prompts.
import { appendFileSync, existsSync, writeFileSync } from 'node:fs';
import { createInterface } from 'node:readline';

const args = process.argv.slice(2);
const id = '01999999-1111-7000-8000-222222222222';
const conflict = process.env.FAKE_CODEX_CONFLICT;
const thread = {
  id, name: 'Motor mount', cwd: process.cwd(), updatedAt: 1790000000,
  model: 'gpt-6.3-astra', reasoningEffort: 'high', status: {type: 'idle'},
  turns: [{items: [
    {id: 'question', type: 'userMessage', content: [{type: 'text', text: 'Check the bolt spacing'}]},
    {id: 'answer', type: 'agentMessage', text: 'The two holes are 47 mm apart.'}
  ]}]
};
const log = record => {
  if (process.env.FAKE_CODEX_LOG) appendFileSync(process.env.FAKE_CODEX_LOG, JSON.stringify(record) + '\n');
};
const send = response => console.log(JSON.stringify(response));
if (args[0] === 'app-server') {
  let clientId;
  let reads = 0;
  // A second open simulates a reply added from another client.
  for await (const line of createInterface({ input: process.stdin })) {
    const request = JSON.parse(line);
    if (request.id === undefined) continue;
    log({method: request.method, threadId: request.params.threadId, model: request.params.model});
    if (request.method === 'thread/queue/add') {
      const {threadId, input, clientUserMessageId} = request.params;
      const text = input[0].text;
      if (threadId !== id || !clientUserMessageId || !text.includes('Shared question') ||
          !text.includes('[The model now') || !text.includes('--cad-call') || process.env.CAD_MARKUP_AUTH) process.exit(1);
      clientId = clientUserMessageId;
      send({id: request.id, result: {queuedSubmission: {id: 'queued', clientUserMessageId}}});
      continue;
    }
    if (request.method === 'thread/turns/list') {
      const items = [{id:'shared',type:'userMessage',clientId,content:[{type:'text',text:'Shared question'}]},
                     {id:'comment',type:'agentMessage',text:'Checking.'}];
      if (++reads > 1) items.push({id:'final',type:'agentMessage',text:'The two holes are 47 mm apart.'});
      send({id:request.id,result:{data:[
        {id:'unrelated',items:[{id:'other',type:'agentMessage',text:'Unrelated reply'}],status:'completed'},
        {id:'matched',items,status:reads===1?'interrupted':'completed',completedAt:reads===1?null:1}
      ]}});
      continue;
    }
    const marker = process.env.FAKE_CODEX_REFRESH;
    if (marker && request.method === 'thread/read') {
      if (existsSync(marker)) thread.turns.push({items: [
        {id:'repeat-user', type: 'userMessage', content: [{type: 'text', text: 'How many holes?'}]},
        {id:'repeat-answer', type: 'agentMessage', text: 'The two holes are 47 mm apart.'}
      ]});
      else writeFileSync(marker, '');
    }
    const result = request.method === 'thread/list' ? {data: [thread]} : {thread};
    send({id: request.id, result});
  }
} else {
  let marker;
  for await (const chunk of process.stdin) {
    // Only record known fixture markers, never the model summary or prompt.
    if (process.env.FAKE_CODEX_FOLLOWUPS && !marker)
      marker = /^QueueTest-(one|two|three|cancel)\b/.exec(chunk.toString())?.[1];
  }
  if (marker) log({begin:marker});
  const options = {model: args[args.indexOf('--model')+1], resume: args.at(-2),
                   effort: args.find(a => a.startsWith('model_reasoning_effort='))};
  log(options);
  if (args.includes('--ephemeral') || !args.includes('resume') || options.resume !== id ||
      !args.includes('--ignore-user-config') || !args.includes('read-only')) process.exit(1);
  if (conflict !== 'before') send({type: 'thread.started', thread_id: id});
  if (conflict) {
    console.error('thread-store conflict: thread ' + id + ' already has an active writer');
    process.exitCode = 1;
  } else {
    if (marker) {
      await new Promise(resolve=>setTimeout(resolve,350));
      log({end:marker});
    }
    send({type: 'item.completed', item: {type: 'agent_message', text: 'The two holes are 47 mm apart.'}});
    send({type: 'turn.completed'});
  }
}
