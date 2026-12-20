// Local fixture for the saved-thread protocol. Never reads user sessions or logs prompts.
import { appendFileSync, existsSync, writeFileSync } from 'node:fs';
import { createInterface } from 'node:readline';

const args = process.argv.slice(2);
const id = '01999999-1111-7000-8000-222222222222';
const thread = {
  id, name: 'Motor mount', cwd: process.cwd(), updatedAt: 1790000000,
  model: 'gpt-6.3-astra', reasoningEffort: 'high', status: {type: 'idle'},
  turns: [{items: [
    {type: 'userMessage', content: [{type: 'text', text: 'Check the bolt spacing'}]},
    {type: 'agentMessage', text: 'The two holes are 47 mm apart.'}
  ]}]
};
const log = record => {
  if (process.env.FAKE_CODEX_LOG) appendFileSync(process.env.FAKE_CODEX_LOG, JSON.stringify(record) + '\n');
};
const send = response => console.log(JSON.stringify(response));
if (args[0] === 'app-server') {
  // A second open simulates a reply added from another client.
  for await (const line of createInterface({ input: process.stdin })) {
    const request = JSON.parse(line);
    if (request.id === undefined) continue;
    log({method: request.method, threadId: request.params.threadId, model: request.params.model});
    const marker = process.env.FAKE_CODEX_REFRESH;
    if (marker && request.method === 'thread/read') {
      if (existsSync(marker)) thread.turns.push({items: [
        {type: 'userMessage', content: [{type: 'text', text: 'How many holes?'}]},
        {type: 'agentMessage', text: 'Two.'}
      ]});
      else writeFileSync(marker, '');
    }
    const result = request.method === 'thread/list' ? {data: [thread]} : {thread};
    send({id: request.id, result});
  }
} else {
  for await (const chunk of process.stdin) { /* consume without recording */ }
  const options = {model: args[args.indexOf('--model')+1], resume: args.at(-2),
                   effort: args.find(a => a.startsWith('model_reasoning_effort='))};
  log(options);
  if (args.includes('--ephemeral') || !args.includes('resume') || options.resume !== id ||
      !args.includes('--ignore-user-config') || !args.includes('read-only')) process.exit(1);
  send({type: 'thread.started', thread_id: id});
  send({type: 'item.completed', item: {type: 'agent_message', text: 'The two holes are 47 mm apart.'}});
  send({type: 'turn.completed'});
}
