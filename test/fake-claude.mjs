// Stands in for Claude Code in the smoke test. Speaks the same stream-json protocol as
// `claude -p --input-format stream-json --output-format stream-json`: echoes messages back
// as streamed text, and asks for permission (control_request) when told "tool please".
// Logs its arguments to FAKE_CLAUDE_LOG so the test can check how it was started.
import fs from 'node:fs';
import readline from 'node:readline';

const args = process.argv.slice(2);
if (process.env.FAKE_CLAUDE_LOG) fs.appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify({ args, cwd: process.cwd(), chatId: process.env.CAD_MARKUP_CHAT_ID }) + '\n');
const sid = args[args.indexOf('--session-id') + 1] || args[args.indexOf('--resume') + 1];
const out = (o) => process.stdout.write(JSON.stringify(o) + '\n');
const result = (subtype = 'success') => out({ type: 'result', subtype, is_error: subtype !== 'success', session_id: sid });
const say = (text) => {
  out({ type: 'stream_event', event: { type: 'message_start', message: { id: 'm1' } } });
  const half = Math.ceil(text.length / 2);
  for (const part of [text.slice(0, half), text.slice(half)]) out({ type: 'stream_event', event: { type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text: part } } });
  out({ type: 'assistant', message: { id: 'm1', role: 'assistant', content: [{ type: 'text', text }] } });
};

out({ type: 'system', subtype: 'init', session_id: sid, cwd: process.cwd() });
const rl = readline.createInterface({ input: process.stdin });
rl.on('line', (line) => {
  const j = JSON.parse(line);
  if (j.type === 'user') {
    const text = j.message.content.filter(c => c.type === 'text').map(c => c.text).join(' ');
    if (process.env.FAKE_CLAUDE_LOG) fs.appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify({ message: text }) + '\n');
    if (text.includes('think please')) {
      // Thinks, then starts writing a cad_edit and is slow to finish it (a big edit streaming).
      const ev = (event) => out({ type: 'stream_event', event });
      ev({ type: 'message_start', message: { id: 'm5' } });
      ev({ type: 'content_block_start', index: 0, content_block: { type: 'thinking', thinking: '' } });
      ev({ type: 'content_block_delta', index: 0, delta: { type: 'thinking_delta', thinking: 'The user wants a bracket. I will sketch the base plate first.' } });
      ev({ type: 'content_block_start', index: 1, content_block: { type: 'tool_use', id: 'tu4', name: 'mcp__cad__cad_edit', input: {} } });
      setTimeout(() => { say('Done.'); result(); }, 9000);
    } else if (text.includes('edit please')) {
      // A CAD tool call, like Claude editing the model; "slow" keeps the turn open for a while.
      out({ type: 'assistant', message: { id: 'm3', role: 'assistant', content: [{ type: 'tool_use', id: 'tu2', name: 'mcp__cad__cad_edit',
        input: { ops: [{ op: 'set', id: 'wall', path: 'depth', value: 5 }], summary: 'thicker wall' } }] } });
      setTimeout(() => { say('Done.'); result(); }, text.includes('slow') ? 9000 : 300);
    } else if (text.includes('background please')) {
      // Ends the turn, then starts one by itself later (a background job finished).
      say('Started it in the background.');
      result();
      setTimeout(() => {
        out({ type: 'assistant', message: { id: 'm4', role: 'assistant', content: [{ type: 'tool_use', id: 'tu3', name: 'Read', input: { file_path: 'C:/build/output.log' } }] } });
        setTimeout(() => { say('The build finished.'); result(); }, 9000);
      }, 2000);
    } else if (text.includes('tool please')) {
      out({ type: 'control_request', request_id: 'perm-1', request: { subtype: 'can_use_tool', tool_name: 'Bash', input: { command: 'echo hi' } } });
    } else {
      say(`Echo: ${text.split('\n\n[The model now')[0]}`);  // not the model summary the app appends
      result();
    }
  } else if (j.type === 'control_response') {
    const allowed = j.response.response.behavior === 'allow';
    out({ type: 'assistant', message: { id: 'm2', role: 'assistant', content: [{ type: 'tool_use', id: 'tu1', name: 'Bash', input: { command: 'echo hi' } }] } });
    out({ type: 'user', message: { role: 'user', content: [{ type: 'tool_result', tool_use_id: 'tu1', is_error: !allowed, content: allowed ? 'hi' : 'denied by the user' }] } });
    say(allowed ? 'allowed' : 'denied');
    result();
  } else if (j.type === 'control_request' && j.request.subtype === 'interrupt') {
    result('error_during_execution');
  } else if (j.type === 'control_request') {
    // set_model, apply_flag_settings, ...: logged so the test can check how a chat was routed.
    if (process.env.FAKE_CLAUDE_LOG) fs.appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify({ control: j.request }) + '\n');
    out({ type: 'control_response', response: { subtype: 'success', request_id: j.request_id, response: {} } });
  }
});
rl.on('close', () => process.exit(0));
